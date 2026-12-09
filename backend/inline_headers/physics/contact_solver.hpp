// =========================================================================
// inline_headers/physics/contact_solver.hpp : sequential-impulse contact solver
// =========================================================================
// Replaces the old per-contact "apply one impulse and move on" response. What was wrong with it, and what replaces each part:
//
//  1. Inertia in the wrong frame. A body's inertia is diagonal only in its OWN axes, but it was multiplied component-wise into
//     world-space torques. Now the world-frame inverse inertia matrix R * Iinv * R^T is used (rigid_math.hpp).
//  2. One averaged contact point for a face contact. Now a manifold of up to four points (manifold.hpp), so a resting body is
//     supported across its real contact patch and does not rock.
//  3. Impulses applied once and forgotten. A contact can only PUSH. The solver accumulates each contact's impulse over its
//     iterations and clamps the TOTAL (normal >= 0, friction inside the Coulomb cone of the accumulated normal impulse), which
//     is what stops contacts fighting each other and creating energy.
//  4. Restitution applied to every contact. A box resting under gravity has a tiny approach speed each substep, and bouncing it
//     is how a resting body gets kicked into the air. Restitution now applies only above a threshold closing speed.
//  5. Penetration fixed by adding velocity. That injects energy. Now it is fixed by a separate "split impulse" pass that moves
//     positions only and never changes a velocity.
//  6. No memory between steps. Impulses from the previous step warm-start the next, so stacks settle instead of re-solving
//     from zero every frame.
#ifndef PHYSICS_CONTACT_SOLVER_HPP
#define PHYSICS_CONTACT_SOLVER_HPP

#include "rigid_math.hpp"
#include <vector>
#include <unordered_map>
#include <cstdint>
#include <cmath>
#include <algorithm>

namespace ContactSolver {
using namespace RigidMath;

// What the solver needs to know about a body. It reads and writes velocities and (for position correction) the position.
struct Body {
    V3 position, velocity, angularVelocity;      // world frame
    float invMass = 0;                           // 0 = immovable
    M3 invInertiaWorld = Zero3();                // R * Iinv_local * R^T; recomputed each step from the orientation
    float restitution = 0.3f, friction = 0.5f;
    bool isStatic() const { return invMass == 0; }
};

struct Tuning {
    float restitutionThreshold = 1.0f;   // closing speed (m/s) below which a contact does not bounce at all
    float slop = 0.005f;                 // penetration tolerated before it is corrected (stops jitter from constant tiny correction)
    float baumgarte = 0.2f;              // fraction of the remaining penetration corrected per step
    float maxCorrection = 0.2f;          // never move a body further than this in one correction pass
    float maxPushOutSpeed = 4.0f;        // cap on the speed a penetration correction may impart (only used by the velocity bias path)
    float restingSlopSpeed = 0.01f;      // speeds below this are treated as zero when deciding whether a contact is at rest
};

// One contact point between bodies a and b (indices into the body array). normal points from a to b.
struct Point {
    V3 position;                         // world
    float depth = 0;                     // overlap, > 0 penetrating
    // solver state, filled in by Prepare():
    V3 rA, rB;                           // from each body's centre to the point
    float normalMass = 0, tangentMass[2] = { 0, 0 }, velocityBias = 0;
    // accumulated impulses (these persist between steps for warm starting, matched by key)
    float normalImpulse = 0, tangentImpulse[2] = { 0, 0 };
    uint32_t key = 0;                    // identifies this point between steps (feature id), so its impulse can be reused
};
struct Contact {
    int a = -1, b = -1; V3 normal{ 0, 1, 0 }; V3 tangent[2];
    float friction = 0.5f, restitution = 0;
    std::vector<Point> points;
    // Filled in by Prepare for a contact that is a real impact (some point has a restitution target): the two bodies' state before
    // any impulse and their combined kinetic energy then, so Finish() can check the solve did not return more than it was given.
    bool impact = false; V3 preVelA, preAngA, preVelB, preAngB; float preEnergy = 0;
};

inline void TangentBasis(V3 n, V3& t0, V3& t1) {
    t0 = std::fabs(n.x) >= 0.57735f ? Normalized(V3{ n.y, -n.x, 0 }) : Normalized(V3{ 0, n.z, -n.y });
    t1 = Cross(n, t0);
}

inline V3 PointVelocity(const Body& b, V3 r) { return b.velocity + Cross(b.angularVelocity, r); }

// Kinetic energy of one body: 0.5 m v.v + 0.5 w.(I w), where I is the world inertia. The solver only holds the INVERSE inertia, so
// I w is found by solving  invI * L = w  for the angular momentum L with a 3x3 inverse. An immovable body has none.
inline float KineticEnergy(const Body& b) {
    if (b.invMass <= 0) return 0;
    float e = 0.5f * Dot(b.velocity, b.velocity) / b.invMass;
    const M3& A = b.invInertiaWorld;
    const float det = A.m[0][0] * (A.m[1][1] * A.m[2][2] - A.m[1][2] * A.m[2][1]) - A.m[0][1] * (A.m[1][0] * A.m[2][2] - A.m[1][2] * A.m[2][0]) + A.m[0][2] * (A.m[1][0] * A.m[2][1] - A.m[1][1] * A.m[2][0]);
    if (std::fabs(det) > 1e-18f) {
        M3 I;           // adjugate / determinant
        I.m[0][0] = (A.m[1][1] * A.m[2][2] - A.m[1][2] * A.m[2][1]) / det; I.m[0][1] = (A.m[0][2] * A.m[2][1] - A.m[0][1] * A.m[2][2]) / det; I.m[0][2] = (A.m[0][1] * A.m[1][2] - A.m[0][2] * A.m[1][1]) / det;
        I.m[1][0] = (A.m[1][2] * A.m[2][0] - A.m[1][0] * A.m[2][2]) / det; I.m[1][1] = (A.m[0][0] * A.m[2][2] - A.m[0][2] * A.m[2][0]) / det; I.m[1][2] = (A.m[0][2] * A.m[1][0] - A.m[0][0] * A.m[1][2]) / det;
        I.m[2][0] = (A.m[1][0] * A.m[2][1] - A.m[1][1] * A.m[2][0]) / det; I.m[2][1] = (A.m[0][1] * A.m[2][0] - A.m[0][0] * A.m[2][1]) / det; I.m[2][2] = (A.m[0][0] * A.m[1][1] - A.m[0][1] * A.m[1][0]) / det;
        e += 0.5f * Dot(b.angularVelocity, I * b.angularVelocity);
    }
    return e;
}

// Effective mass along direction d for a contact at arms (rA, rB):  1 / ( invMassA + invMassB + d . ( (IA (rA x d)) x rA + (IB (rB x d)) x rB ) )
inline float EffectiveMass(const Body& A, const Body& B, V3 rA, V3 rB, V3 d) {
    const V3 raxd = Cross(rA, d), rbxd = Cross(rB, d);
    const float k = A.invMass + B.invMass + Dot(Cross(A.invInertiaWorld * raxd, rA), d) + Dot(Cross(B.invInertiaWorld * rbxd, rB), d);
    return k > 1e-12f ? 1.0f / k : 0.0f;
}

inline void ApplyImpulse(Body& A, Body& B, V3 rA, V3 rB, V3 P) {      // P acts on B, -P on A
    A.velocity -= P * A.invMass;  A.angularVelocity -= A.invInertiaWorld * Cross(rA, P);
    B.velocity += P * B.invMass;  B.angularVelocity += B.invInertiaWorld * Cross(rB, P);
}

// Computes the per-point constants for this step. `dt` is the substep. Restitution is a velocity bias applied ONCE, from the closing
// speed measured BEFORE any impulse, and only when that speed exceeds the threshold.
inline void Prepare(std::vector<Body>& bodies, std::vector<Contact>& contacts, float dt, const Tuning& tune, bool warmStart) {
    (void)dt;
    for (Contact& c : contacts) {
        Body& A = bodies[c.a]; Body& B = bodies[c.b];
        TangentBasis(c.normal, c.tangent[0], c.tangent[1]);
        c.impact = false;
        for (Point& p : c.points) {
            p.rA = p.position - A.position; p.rB = p.position - B.position;
            p.normalMass = EffectiveMass(A, B, p.rA, p.rB, c.normal);
            p.tangentMass[0] = EffectiveMass(A, B, p.rA, p.rB, c.tangent[0]); p.tangentMass[1] = EffectiveMass(A, B, p.rA, p.rB, c.tangent[1]);
            // Measured BEFORE the warm start touches any velocity, so it is the true pre-impact closing speed.
            const float closing = -Dot(PointVelocity(B, p.rB) - PointVelocity(A, p.rA), c.normal);       // > 0 means approaching
            p.velocityBias = (closing > tune.restitutionThreshold) ? c.restitution * closing : 0.0f;       // bounce only a real impact
            if (p.velocityBias > 0.0f) c.impact = true;
            if (warmStart) ApplyImpulse(A, B, p.rA, p.rB, c.normal * p.normalImpulse + c.tangent[0] * p.tangentImpulse[0] + c.tangent[1] * p.tangentImpulse[1]);
            else { p.normalImpulse = 0; p.tangentImpulse[0] = p.tangentImpulse[1] = 0; }
        }
        if (c.impact) { c.preVelA = A.velocity; c.preAngA = A.angularVelocity; c.preVelB = B.velocity; c.preAngB = B.angularVelocity; c.preEnergy = KineticEnergy(A) + KineticEnergy(B); }
    }
}

// Run after the velocity sweeps. A real impact (restitution above zero) must not leave its two bodies with more kinetic energy than they
// arrived with. Restitution sets a normal-velocity target from the pre-impact closing speed, and friction at an off-centre point then
// feeds rotation, which moves the contact point's normal speed again; the coupled result is not bounded by energy, and measured it
// returned up to +8.5% on a perfectly elastic glancing hit. When that happens the velocity CHANGE is scaled back toward the
// pre-impact state by the largest fraction that restores the energy to its starting value (found by bisection, the energy is smooth
// in that fraction). A resting or sliding contact has no restitution target, is not an impact, and is never touched.
inline void Finish(std::vector<Body>& bodies, std::vector<Contact>& contacts) {
    for (Contact& c : contacts) {
        if (!c.impact) continue;
        Body& A = bodies[c.a]; Body& B = bodies[c.b];
        const float after = KineticEnergy(A) + KineticEnergy(B);
        if (after <= c.preEnergy * 1.0005f) continue;                                  // within rounding of the energy it came in with
        const V3 vA = A.velocity, wA = A.angularVelocity, vB = B.velocity, wB = B.angularVelocity;
        float lo = 0.0f, hi = 1.0f;                                                    // fraction of the change kept: 0 = pre-impact, 1 = as solved
        for (int i = 0; i < 24; ++i) {
            const float m = 0.5f * (lo + hi);
            A.velocity = c.preVelA + (vA - c.preVelA) * m; A.angularVelocity = c.preAngA + (wA - c.preAngA) * m;
            B.velocity = c.preVelB + (vB - c.preVelB) * m; B.angularVelocity = c.preAngB + (wB - c.preAngB) * m;
            if (KineticEnergy(A) + KineticEnergy(B) <= c.preEnergy) lo = m; else hi = m;
        }
        A.velocity = c.preVelA + (vA - c.preVelA) * lo; A.angularVelocity = c.preAngA + (wA - c.preAngA) * lo;
        B.velocity = c.preVelB + (vB - c.preVelB) * lo; B.angularVelocity = c.preAngB + (wB - c.preAngB) * lo;
    }
}

// One Gauss-Seidel sweep over every contact. Normal first, then friction: the friction cone is a fraction of the normal impulse, so
// it is built from the normal impulse as it stands after this sweep's normal solve rather than the previous sweep's. (Measured on a
// sliding box, the order did not change the result there; it is kept because it is the standard order and makes the cone consistent.)
inline void SolveVelocity(std::vector<Body>& bodies, std::vector<Contact>& contacts) {
    for (Contact& c : contacts) {
        Body& A = bodies[c.a]; Body& B = bodies[c.b];
        for (Point& p : c.points) {
            // normal: drive the closing speed to the restitution target, then clamp the ACCUMULATED impulse to be >= 0 (a contact never pulls)
            const V3 rv = PointVelocity(B, p.rB) - PointVelocity(A, p.rA);
            const float vn = Dot(rv, c.normal);
            const float lambda = -(vn - p.velocityBias) * p.normalMass;
            const float old = p.normalImpulse; const float nw = std::fmax(0.0f, old + lambda);
            p.normalImpulse = nw; ApplyImpulse(A, B, p.rA, p.rB, c.normal * (nw - old));
        }
        for (Point& p : c.points) {
            // friction, two tangent directions, clamped to the Coulomb cone of the ACCUMULATED normal impulse
            for (int t = 0; t < 2; ++t) {
                const V3 rv = PointVelocity(B, p.rB) - PointVelocity(A, p.rA);
                const float lambda = -Dot(rv, c.tangent[t]) * p.tangentMass[t];
                const float maxF = c.friction * p.normalImpulse;
                const float old = p.tangentImpulse[t]; const float nw = std::fmax(-maxF, std::fmin(maxF, old + lambda));
                p.tangentImpulse[t] = nw; ApplyImpulse(A, B, p.rA, p.rB, c.tangent[t] * (nw - old));
            }
        }
    }
}

// Split-impulse position correction: moves positions apart by a fraction of the penetration beyond `slop`. It changes NO velocity, so
// it cannot add kinetic energy, which is the whole reason it exists. Moves are shared by inverse mass.
inline void SolvePosition(std::vector<Body>& bodies, std::vector<Contact>& contacts, const Tuning& tune) {
    for (Contact& c : contacts) {
        Body& A = bodies[c.a]; Body& B = bodies[c.b]; const float wsum = A.invMass + B.invMass; if (wsum <= 0) continue;
        float deepest = 0; for (const Point& p : c.points) deepest = std::fmax(deepest, p.depth);
        const float corr = std::fmin(tune.maxCorrection, tune.baumgarte * std::fmax(0.0f, deepest - tune.slop)); if (corr <= 0) continue;
        A.position -= c.normal * (corr * A.invMass / wsum); B.position += c.normal * (corr * B.invMass / wsum);
        for (Point& p : c.points) p.depth = std::fmax(0.0f, p.depth - corr);          // the corrected overlap, so repeated passes converge
    }
}

} // namespace ContactSolver
#endif
