// =========================================================================
// inline_headers/physics/physics.hpp
// =========================================================================
// A small, self-contained rigid-body physics core -- the physics sibling
// of renderer.hpp. Reuses Graphics::Vec3 and its math helpers so a body's
// position is the exact same type the renderer projects, no conversion
// needed at the boundary.
//
// Scope: sphere and box shapes (boxes are properly ORIENTED -- collision
// respects each body's current rotation via an OBB separating-axis test,
// not just its axis-aligned bounding box), naive O(n^2) broad+narrow
// phase, impulse-based resolution with positional correction, and full
// angular dynamics (rotation, torque, rolling via friction). A body's
// rotation can be locked (Body::SetRotationLocked) so physics only ever
// moves its position, never its orientation, while direct teleport-style
// sets (PhysicsBody:SetRotation) still work regardless of the lock.
#ifndef PHYSICS_HPP
#define PHYSICS_HPP

#include "../graphics/renderer.hpp"
#include "rigid_math.hpp"   // matrices, world-frame inertia, and Euler<->quaternion conversions that match RotateLocalToWorld
#include "geometry.hpp"     // convex hull, mass properties, box/sphere fitting, convex decomposition
#include "hull_build.hpp"   // true convex hull + merged faces + exact mass properties for any vertex cloud
#include "manifold.hpp"     // contact patch (up to 4 points) for two convex polytopes
#include "assembly.hpp"     // combined mass, balance point and inertia of welded parts
#include "autofit.hpp"     // chooses a sphere, box, hull or set of convex pieces for a mesh without being told
#include "contact_solver.hpp" // sequential-impulse solver: accumulated clamped impulses, warm start, split-impulse position correction

#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <array>
#include <string>
#include <cstdint>
#include <cmath>
#include <algorithm>

namespace Physics {

using Graphics::Vec3;
using Graphics::Dot;
using Graphics::Cross;
using Graphics::Subtract;
using Graphics::Normalize;

// =========================================================================
// QUALITY / DYNAMIC LEVEL SHIFTING
// =========================================================================
// Higher levels run more integration substeps and more collision-
// resolution iterations per Step() -- more accurate (less tunneling,
// firmer stacking) but proportionally pricier. World::AutoAdjustQuality
// picks a level automatically each Step based on how many active bodies
// exist, unless manualQuality is set (see World::quality / SetQuality).
enum class QualityLevel : int { Low = 0, Medium = 1, High = 2, Ultra = 3 };

struct QualityProfile {
    int substeps;
    int iterations;
};

inline QualityProfile GetQualityProfile(QualityLevel level) {
    switch (level) {
        case QualityLevel::Low:    return {1, 1};
        case QualityLevel::Medium: return {2, 2};
        case QualityLevel::High:   return {4, 4};
        case QualityLevel::Ultra:  return {8, 6};
    }
    return {2, 2};
}

// =========================================================================
// COLLISION SHAPES
// =========================================================================
enum class ShapeType : int { Sphere = 0, Box = 1, Hull = 2 };

// A Hull is an arbitrary CONVEX polyhedron -- the physics counterpart of
// a MeshObject's Vertices/Faces, letting collision test against the
// mesh's ACTUAL geometry (every real face normal + edge) instead of a
// box/sphere standing in for it. Concave meshes are NOT supported --
// every face/edge test below assumes convexity; a concave mesh needs to
// be split into convex pieces (each its own Hull-shaped Body) by whoever
// builds it. All fields here are LOCAL-space (relative to the owning
// Body's position/rotation) and precomputed once by Shape::SetHull, not
// every collision check.
struct HullData {
    std::vector<Vec3> vertices;   // as given, local-space
    std::vector<Vec3> faceNormals; // one per face, deduplicated, local-space unit vectors
    std::vector<Vec3> edgeDirs;    // one per unique edge direction, deduplicated (parallel/anti-parallel merged), local-space unit vectors
    std::vector<std::vector<int>> faces;  // merged polygons (index into `vertices`), counter-clockwise from outside: what the contact manifold clips
    Vec3 comOffset{0.0f, 0.0f, 0.0f};     // where the ORIGINAL mesh coordinates' balance point sat; vertices are stored relative to it
    float volume = 0.0f;                   // exact convex volume (density 1)
    float inertiaTensor[3][3] = {};        // exact, about the centre of mass, density 1, in local axes (not only the diagonal)
    bool exact = false;                    // true when built by BuildFrom, so mass properties above are real and not the old AABB stand-in
    Vec3 aabbHalfExtents{0.5f, 0.5f, 0.5f}; // local-space AABB of `vertices` -- used only as a cheap volume/inertia stand-in, see ComputeVolume/ComputeInertia
};

struct Shape {
    ShapeType type = ShapeType::Sphere;
    float radius = 0.5f;                 // used when type == Sphere
    Vec3 halfExtents{0.5f, 0.5f, 0.5f};   // used when type == Box -- ORIENTED per the owning Body's rotation, see BoxVsBox
    HullData hull;                        // used when type == Hull, see SetHull below

    // Builds this shape's convex hull data from a mesh's raw vertex list
    // and face list (each face 3+ 1-based-elsewhere-but-0-based-HERE
    // indices, wound counter-clockwise viewed from outside -- the SAME
    // convention MeshObject/draw_mesh already documents and requires for
    // correct shading, so a mesh that renders correctly also collides
    // correctly with no extra work). Call this once after construction;
    // it does the one-time face-normal/edge extraction and dedup work so
    // per-Step collision checks don't have to.
    // Builds a collision hull from a mesh.
    //
    // The vertices you pass are kept EXACTLY as given, in the mesh's own coordinates, so a visual bound to the body never shifts. What
    // changes from before is that nothing is taken on faith any more:
    //   * the true convex hull of the vertices is built (interior points, duplicates and a non-convex mesh all become the convex shell
    //     that actually encloses them), instead of trusting the mesh to already be a convex solid,
    //   * its faces are kept and merged into polygons (a cube face is one square), which is what the contact manifold clips,
    //   * exact volume, centre of mass and inertia tensor come from the hull, replacing the bounding-box stand-in. The offset of the
    //     centre of mass from the mesh origin is recorded in `comOffset`; Body::comLocal uses it so the body spins about its balance
    //     point (see SetHullFrom on Body).
    // `faces` (the mesh's own face list) is no longer needed to build the hull and is accepted only for compatibility. Returns false and
    // leaves the shape unchanged if the vertices cannot form a solid (fewer than four, or all in one plane), with `why` explaining.
    bool BuildHullFrom(const std::vector<Vec3>& localVertices, std::string* why = nullptr) {
        std::vector<Geo::V3> pts; pts.reserve(localVertices.size()); for (const Vec3& v : localVertices) pts.push_back({ v.x, v.y, v.z });
        HullBuild::Built built; std::string reason;
        if (!HullBuild::Build(pts, built, reason)) { if (why) *why = reason; return false; }
        type = ShapeType::Hull;
        hull = HullData();
        // vertices go back into the MESH's coordinates (the builder re-centred them on the balance point)
        hull.vertices.reserve(built.vertices.size());
        for (const Geo::V3& v : built.vertices) hull.vertices.push_back({ v.x + built.centerOfMass.x, v.y + built.centerOfMass.y, v.z + built.centerOfMass.z });
        hull.faces = built.faces;
        hull.comOffset = { built.centerOfMass.x, built.centerOfMass.y, built.centerOfMass.z };
        hull.volume = built.volume;
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) hull.inertiaTensor[i][j] = built.inertia[i][j];
        hull.exact = true;
        // axis-aligned half size, kept for the cheap bounds queries that still use it
        Vec3 lo = hull.vertices[0], hi = hull.vertices[0];
        for (const Vec3& v : hull.vertices) { lo = { (std::min)(lo.x, v.x), (std::min)(lo.y, v.y), (std::min)(lo.z, v.z) }; hi = { (std::max)(hi.x, v.x), (std::max)(hi.y, v.y), (std::max)(hi.z, v.z) }; }
        hull.aabbHalfExtents = { (hi.x - lo.x) * 0.5f, (hi.y - lo.y) * 0.5f, (hi.z - lo.z) * 0.5f };
        // SAT axes: every merged face's normal, and every distinct edge direction
        auto addUnique = [](std::vector<Vec3>& list, Vec3 axis, bool mergeOpposites) {
            const float len = std::sqrt(Dot(axis, axis)); if (len < 0.00001f) return; axis = { axis.x / len, axis.y / len, axis.z / len };
            for (const Vec3& e : list) { const float d = Dot(e, axis); if (d > 0.9995f) return; if (mergeOpposites && d < -0.9995f) return; }
            list.push_back(axis); };
        for (const std::vector<int>& f : hull.faces) {
            Vec3 n{ 0, 0, 0 }; for (size_t i = 0; i < f.size(); ++i) { const Vec3 a = hull.vertices[f[i]], b2 = hull.vertices[f[(i + 1) % f.size()]]; n.x += (a.y - b2.y) * (a.z + b2.z); n.y += (a.z - b2.z) * (a.x + b2.x); n.z += (a.x - b2.x) * (a.y + b2.y); }
            addUnique(hull.faceNormals, n, false);
            for (size_t i = 0; i < f.size(); ++i) addUnique(hull.edgeDirs, Subtract(hull.vertices[f[(i + 1) % f.size()]], hull.vertices[f[i]]), true);
        }
        return true;
    }
    // Compatibility entry point: the old signature. Builds the hull from the vertices alone; a failure leaves the shape as an empty
    // hull, as before, rather than throwing.
    void SetHull(const std::vector<Vec3>& localVertices, const std::vector<std::vector<int>>& /*faces*/) {
        std::string why;
        if (BuildHullFrom(localVertices, &why)) return;
        // No hull means no volume: a flat sheet (a floor, wall or ramp) or a line. That is a normal thing to collide with, so give it a
        // thin solid along its own plane instead of leaving it as bare vertices, which have nothing for a collision test to separate on
        // (measured: a cube dropped on such a plane floated 31 cm above it).
        std::vector<Geo::V3> pts; pts.reserve(localVertices.size()); for (const Vec3& v : localVertices) pts.push_back({ v.x, v.y, v.z });
        Geo::OrientedBox box; std::string fwhy;
        if (AutoFit::FitFlat(pts, 0.1f, box, fwhy)) {
            std::vector<Vec3> corners; corners.reserve(8);
            for (int i = 0; i < 8; ++i) { const float sx = (i & 1) ? 1.0f : -1.0f, sy = (i & 2) ? 1.0f : -1.0f, sz = (i & 4) ? 1.0f : -1.0f;
                const Geo::V3 c = box.center + box.axis[0] * (sx * box.halfExtents.x) + box.axis[1] * (sy * box.halfExtents.y) + box.axis[2] * (sz * box.halfExtents.z); corners.push_back({ c.x, c.y, c.z }); }
            if (BuildHullFrom(corners, &why)) return;
        }
        type = ShapeType::Hull; hull = HullData(); hull.vertices = localVertices;      // nothing usable at all (e.g. every point identical)
    }
};

// Solid-shape volume -- used by Body::SetDensity to derive mass (mass =
// density * volume) instead of setting mass directly.
inline float ComputeVolume(const Shape& shape) {
    if (shape.type == ShapeType::Sphere) {
        return (4.0f / 3.0f) * 3.14159265f * shape.radius * shape.radius * shape.radius;
    }
    if (shape.type == ShapeType::Hull && shape.hull.exact) return shape.hull.volume;
    if (shape.type == ShapeType::Hull) {
        // Approximation: the hull's own local AABB volume, not its true
        // (generally smaller) convex volume -- exact convex-polyhedron
        // volume needs a full tetrahedron decomposition; this is the
        // same tier of approximation ComputeInertia below already makes.
        return 8.0f * shape.hull.aabbHalfExtents.x * shape.hull.aabbHalfExtents.y * shape.hull.aabbHalfExtents.z;
    }
    // Box full dimensions are (2*hx, 2*hy, 2*hz).
    return 8.0f * shape.halfExtents.x * shape.halfExtents.y * shape.halfExtents.z;
}

// =========================================================================
// RIGID BODY
// =========================================================================
// =========================================================================
// QUATERNION -- internal-only, exact rigid-body orientation integration
// =========================================================================
// WHY THIS EXISTS: Body::rotation is Euler angles (x,y,z radians), and
// Integrate USED to just do `rotation.x += angularVelocity.x * dt` per
// axis independently. That's only mathematically valid for rotation
// about ONE fixed axis -- real tumbling (the multi-axis spin a dropped/
// bounced object actually has) does NOT compose that way, and naive
// per-axis addition drifts further from the true orientation every
// step, compounding into complete nonsense within a few seconds (this
// was measured: ~1.85 out of a max possible matrix-element error of 2.0
// after 5 simulated seconds of realistic tumbling -- i.e. totally wrong,
// not just "a little off"). A quaternion integrated via the proper
// angular-velocity exponential map has no such drift (measured ~0.006
// error under the same test) and has no per-step compounding error
// source at all beyond ordinary floating point noise.
//
// Body carries a persistent `orientation` quaternion, integrated here
// exactly, and `rotation` (Euler) is re-derived FROM it every step purely
// so every OTHER system in this file (RotateLocalToWorld, BoxVsBox,
// rendering via body_get_rotation) keeps working completely unchanged --
// they only ever read Euler `rotation`, never touch `orientation`
// directly. Any code that writes `rotation` directly instead of going
// through Integrate (body_set_rotation, ApplyWelds) MUST also call
// QuatFromEuler to resync `orientation`, or the next Step would integrate
// from a stale orientation and silently undo the direct set.
struct Quaternion {
    float w = 1.0f, x = 0.0f, y = 0.0f, z = 0.0f;
};

inline Quaternion QuatMultiply(const Quaternion& a, const Quaternion& b) {
    return {
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w
    };
}

inline Quaternion QuatNormalize(const Quaternion& q) {
    float len = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    if (len < 1e-8f) return {1.0f, 0.0f, 0.0f, 0.0f};
    float inv = 1.0f / len;
    return { q.w * inv, q.x * inv, q.y * inv, q.z * inv };
}

// Euler <-> quaternion, matching the ENGINE's rotation exactly: RotateLocalToWorld, the renderer's matrices and every script's
// GameObject.Rotation all turn a local vector by Rx * Ry * Rz (Z first) in the renderer's row-vector convention, which is the
// textbook X and Z rotations but a Y rotation of the OPPOSITE sense.
//
// These two used to build and read the quaternion with the textbook Y sign. They agreed with EACH OTHER (a round-trip test passed)
// but not with RotateLocalToWorld, so Body::orientation (integrated every step) and Body::rotation (read by collision and
// drawing) described different rotations whenever there was a Y component. A box tilted about X and then spun about world Y
// wandered over the whole sphere instead of sweeping a cone. The implementations live in rigid_math.hpp, where they are tested
// against RotateLocalToWorld directly (tests/physics/euler_test.cpp), and are used here unchanged.
inline Quaternion QuatFromEuler(const Vec3& rotation) {
    const RigidMath::Quat q = RigidMath::FromEngineEuler({ rotation.x, rotation.y, rotation.z });
    return { q.w, q.x, q.y, q.z };
}
inline Vec3 QuatToEuler(const Quaternion& q) {
    const RigidMath::V3 e = RigidMath::ToEngineEuler({ q.w, q.x, q.y, q.z });
    return { e.x, e.y, e.z };
}

// Integrates orientation by dt using world-space angular velocity, via
// the standard exponential-map update (dq/dt = 0.5 * omega_as_pure_quat
// * q), then re-normalizes to cancel floating-point drift in the
// quaternion's own unit-length constraint (NOT the same drift this
// whole struct exists to fix -- this is just normal FP hygiene).
inline Quaternion QuatIntegrate(const Quaternion& q, const Vec3& angularVelocity, float dt) {
    Quaternion omega{ 0.0f, angularVelocity.x, angularVelocity.y, angularVelocity.z };
    Quaternion delta = QuatMultiply(omega, q);
    Quaternion result{
        q.w + delta.w * 0.5f * dt,
        q.x + delta.x * 0.5f * dt,
        q.y + delta.y * 0.5f * dt,
        q.z + delta.z * 0.5f * dt
    };
    return QuatNormalize(result);
}

struct Body {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    Vec3 force{0.0f, 0.0f, 0.0f}; // accumulated this step via ApplyForce; cleared after every Step()

    // Rotation is Euler angles in radians, same convention GameObject.Rotation
    // uses -- so a bound body's rotation drops straight onto the visual
    // object with no conversion. angularVelocity is the corresponding
    // per-axis rate (radians/sec); torque accumulates via ApplyTorque and
    // clears after every Step(), same lifecycle as `force`.
    Vec3 rotation{0.0f, 0.0f, 0.0f};
    Vec3 angularVelocity{0.0f, 0.0f, 0.0f};
    Vec3 torque{0.0f, 0.0f, 0.0f};
    float angularDamping = 0.01f;

    // The actual integrated orientation state -- see the QUATERNION
    // comment block above Quaternion's definition for why `rotation`
    // alone used to drift into nonsense during real multi-axis tumbling.
    // Kept in sync WITH `rotation` at all times: Integrate() advances
    // this and re-derives `rotation` from it every step; anything that
    // writes `rotation` directly (body_set_rotation, ApplyWelds) must
    // call QuatFromEuler to resync this too, or the next Step silently
    // discards that direct set.
    Quaternion orientation{1.0f, 0.0f, 0.0f, 0.0f};

    float mass = 1.0f;
    float invMass = 1.0f; // 0 for static/anchored bodies -- that's what makes them immovable
    float density = 1.0f; // informational unless SetDensity was used to derive `mass` from it; independent of `mass` otherwise
    float restitution = 0.4f;   // bounciness, 0 (no bounce) .. 1 (perfectly elastic). A contact uses min(a, b).
    float friction = 0.2f;      // tangential grip on contact, 0 (ice) .. 1 (very grippy). A contact uses min(a, b). This is also what makes a pushed sphere roll -- see World::ResolveContact.
    float linearDamping = 0.01f; // per-substep velocity decay, crude air-resistance stand-in

    bool isStatic = false; // "anchored" -- infinite mass, forces/impulses/collisions never move it, but other bodies still collide against it
    bool isEnabled = true; // false = frozen in place, skipped by integration AND collision entirely (cheaper than destroying it)

    // When true, this body's orientation is frozen from the physics
    // engine's point of view -- ComputeInverseInertia treats it as having
    // infinite rotational inertia (same trick already used for isStatic),
    // so torque/collision angular response can never spin it, and
    // Integrate skips advancing `rotation` from `angularVelocity` as a
    // second guarantee. Direct teleport-style sets (PhysicsBody:SetRotation
    // -> body_set_rotation) write `rotation` directly and are completely
    // unaffected -- only physics-DRIVEN rotation changes are blocked.
    bool rotationLocked = false;

    // Weld (see World::ApplyWelds): while weldParentId >= 0, this body is
    // KINEMATIC -- Integrate skips it entirely and every Step it's
    // snapped to weldParentId's current position/rotation, offset by
    // the relative transform captured at weld time (WeldTo/body_weld_to)
    // -- so it rides along rigidly, like it's bolted on. invMass is
    // forced to 0 for the same reason isStatic forces it to 0: neither
    // its own forces nor collisions can move it independently. This does
    // NOT roll its mass/inertia into the parent -- the parent doesn't
    // get heavier or harder to spin because of what's welded to it.
    int weldParentId = -1;
    Vec3 weldLocalOffset{0.0f, 0.0f, 0.0f};         // this body's position relative to weldParentId, in the PARENT's local space, captured at weld time
    Vec3 weldLocalRotationOffset{0.0f, 0.0f, 0.0f}; // legacy: Euler difference at weld time. Kept so older code that wrote it still compiles; ApplyWelds uses weldLocalOrientation
    // The child's orientation relative to the parent's, captured at weld time: conj(parent) * child. Rotations compose by multiplying,
    // never by adding Euler angles, which is what the old offset did.
    Quaternion weldLocalOrientation{1.0f, 0.0f, 0.0f, 0.0f};
    // Every body in one weld chain (a parent, its welded children, and theirs) shares one id: the id of the chain's root. Recomputed by
    // World::RefreshWeldGroups each Step. Bodies in the same group are one rigid assembly and never collide with each other. 0 = not welded.
    int weldGroup = 0;

    Shape shape;

    // Where the body's balance point sits relative to `position`, in the body's LOCAL axes. `position` is, and stays, the mesh origin
    // (so a bound visual never shifts), but a free body rotates about its CENTRE OF MASS, not its origin. For a sphere or box that is
    // the origin and this is zero. For a mesh whose origin is at its feet, a corner or a pivot it is not, and rotating about the origin
    // instead made the balance point swing in circles through the air. See CenterOfMass() and SetCenterOfMass().
    Vec3 comLocal{0.0f, 0.0f, 0.0f};
    Vec3 CenterOfMass() const {
        if (comLocal.x == 0.0f && comLocal.y == 0.0f && comLocal.z == 0.0f) return position;
        const RigidMath::V3 r = RigidMath::Rotate({ orientation.w, orientation.x, orientation.y, orientation.z }, { comLocal.x, comLocal.y, comLocal.z });
        return { position.x + r.x, position.y + r.y, position.z + r.z };
    }
    // Moves the body so its centre of mass is at `c`, keeping the current orientation.
    void SetCenterOfMass(const Vec3& c) {
        const RigidMath::V3 r = RigidMath::Rotate({ orientation.w, orientation.x, orientation.y, orientation.z }, { comLocal.x, comLocal.y, comLocal.z });
        position = { c.x - r.x, c.y - r.y, c.z - r.z };
    }

    // Physics groups: a body only collides with another if EACH considers
    // the other's `group` bit present in its own `collidesWith` mask. A
    // body with collidesWith == 0 (or a mask that never matches anything
    // relevant) still gets simulated (gravity/integration still moves it,
    // unless static) but never resolves a contact -- see ShouldCollide.
    uint32_t group = 1;
    uint32_t collidesWith = 0xFFFFFFFFu;

    void SetMass(float m) {
        mass = m;
        invMass = (m > 0.0f) ? (1.0f / m) : 0.0f;
    }

    // Alternative to SetMass: derives mass from density * this body's
    // current shape volume (mass = density * volume). Independent of
    // SetMass otherwise -- changing the shape afterward does NOT
    // auto-recompute mass, call SetDensity again if you want that.
    void SetDensity(float d) {
        density = d;
        float volume = ComputeVolume(shape);
        if (volume > 0.0f) SetMass(d * volume);
    }

    void SetStatic(bool s) {
        isStatic = s;
        if (s) {
            invMass = 0.0f;
            velocity = {0.0f, 0.0f, 0.0f};
            angularVelocity = {0.0f, 0.0f, 0.0f};
        } else {
            invMass = (mass > 0.0f) ? (1.0f / mass) : 0.0f;
        }
    }

    // Locking snaps angularVelocity/torque to zero immediately so a body
    // that was mid-spin freezes instantly instead of coasting to a stop --
    // "only position can be modified" means right away, not eventually.
    void SetRotationLocked(bool locked) {
        rotationLocked = locked;
        if (locked) {
            angularVelocity = {0.0f, 0.0f, 0.0f};
            torque = {0.0f, 0.0f, 0.0f};
        }
    }
};

// Solid-shape moment of inertia about the body's own center, per axis
// (diagonal only -- no cross terms/products of inertia, i.e. this treats
// each axis independently rather than using a full 3x3 tensor). Exact for
// a sphere (isotropic, so this has zero error there); an approximation
// for a box, but a standard and effective one for arcade-style rigid
// body response.
inline Vec3 ComputeInertia(const Shape& shape, float mass) {
    if (mass <= 0.0f) return {0.0f, 0.0f, 0.0f};

    if (shape.type == ShapeType::Sphere) {
        float i = 0.4f * mass * shape.radius * shape.radius; // solid sphere: (2/5) m r^2
        return {i, i, i};
    }

    // A hull built by BuildHullFrom has an exact inertia tensor about its centre of mass (density 1): scale it to this mass. Only the
    // diagonal is returned here, since the rest of this file works with principal-axis inertia; the products of inertia are small for
    // the roughly box-like meshes this engine is used with, and are exposed on hull.inertiaTensor for anything that needs them.
    if (shape.type == ShapeType::Hull && shape.hull.exact && shape.hull.volume > 1e-9f) {
        const float k = mass / shape.hull.volume;
        return { shape.hull.inertiaTensor[0][0] * k, shape.hull.inertiaTensor[1][1] * k, shape.hull.inertiaTensor[2][2] * k };
    }
    // Hull: approximated as a solid box matching the hull's own local
    // AABB half-extents -- exact convex-polyhedron inertia needs the same
    // tetrahedron-decomposition integral ComputeVolume's exact version
    // would; this keeps hull bodies rotating/tumbling believably without
    // that. Reasonable for roughly box-ish/rounded meshes; a very long,
    // thin, or oddly-shaped mesh will feel a bit stiffer or looser than
    // the "true" physical answer.
    Vec3 halfExtents = (shape.type == ShapeType::Hull) ? shape.hull.aabbHalfExtents : shape.halfExtents;

    // Solid box, full dimensions (2hx, 2hy, 2hz): I_xx = (m/12)((2hy)^2+(2hz)^2) = (m/3)(hy^2+hz^2), etc.
    float hx2 = halfExtents.x * halfExtents.x;
    float hy2 = halfExtents.y * halfExtents.y;
    float hz2 = halfExtents.z * halfExtents.z;
    return {
        (mass / 3.0f) * (hy2 + hz2),
        (mass / 3.0f) * (hx2 + hz2),
        (mass / 3.0f) * (hx2 + hy2)
    };
}

inline Vec3 ComputeInverseInertia(const Body& body) {
    // rotationLocked reuses the exact same "treat it as infinite inertia"
    // trick isStatic already relies on -- every torque/collision angular
    // response in this file multiplies by invInertia, so this one check
    // is all it takes to make a locked body's rotation physics-immune
    // everywhere at once, without touching ResolveContact/Integrate/etc.
    if (body.isStatic || body.rotationLocked || body.invMass <= 0.0f) return {0.0f, 0.0f, 0.0f};

    Vec3 inertia = ComputeInertia(body.shape, body.mass);
    return {
        inertia.x > 0.0001f ? 1.0f / inertia.x : 0.0f,
        inertia.y > 0.0001f ? 1.0f / inertia.y : 0.0f,
        inertia.z > 0.0001f ? 1.0f / inertia.z : 0.0f
    };
}

inline bool ShouldCollide(const Body& a, const Body& b, int idA, int idB) {
    if (a.isStatic && b.isStatic) return false; // nothing to resolve between two immovable bodies
    // A directly welded pair (either direction) is meant to sit rigidly
    // together, typically flush/overlapping by design (a wheel welded to
    // a chassis, a panel welded onto a frame) -- without this, the
    // dynamic side would get fought every Step by full-penetration
    // correction against its own now-immovable (invMass 0) welded part.
    if (a.weldParentId == idB || b.weldParentId == idA) return false;
    // ...and the same holds for the whole chain: a grandchild welded through a parent is just as much part of the assembly as the parent.
    if (a.weldGroup != 0 && a.weldGroup == b.weldGroup) return false;
    return (a.group & b.collidesWith) != 0 && (b.group & a.collidesWith) != 0;
}

// Order-independent identity for a body pair, used by World's touch
// tracking (touchingPairs/newCollisions/IsBodyColliding) below -- packs
// the smaller id into the low 32 bits and the larger into the high 32
// bits so (a,b) and (b,a) always hash/compare identically.
inline uint64_t PairKey(int a, int b) {
    uint32_t lo = (uint32_t)((std::min)(a, b));
    uint32_t hi = (uint32_t)((std::max)(a, b));
    return (uint64_t(hi) << 32) | uint64_t(lo);
}

// =========================================================================
// ORIENTATION HELPERS
// =========================================================================
// Rotates a LOCAL-space vector into WORLD-space orientation using a
// body's Euler rotation -- composing Z, then Y, then X, which is the
// EXACT same order window_management.cpp's draw_cube/draw_mesh apply when
// rendering. Keeping this in lockstep with the renderer is the whole
// point: a box's collision shape (BoxVsBox below) now rotates in
// agreement with what's actually drawn, instead of always staying axis-
// aligned no matter how the body has spun.
inline Vec3 RotateLocalToWorld(const Vec3& local, const Vec3& rotation) {
    Graphics::Matrix4x4 rotZ = Graphics::Matrix4x4::RotationZ(rotation.z);
    Graphics::Matrix4x4 rotY = Graphics::Matrix4x4::RotationY(rotation.y);
    Graphics::Matrix4x4 rotX = Graphics::Matrix4x4::RotationX(rotation.x);
    Graphics::Vec4 rZ = rotZ.MultiplyVector(local);
    Vec3 rZ3 = {rZ.x, rZ.y, rZ.z};
    Graphics::Vec4 rY = rotY.MultiplyVector(rZ3);
    Vec3 rY3 = {rY.x, rY.y, rY.z};
    Graphics::Vec4 rX = rotX.MultiplyVector(rY3);
    return {rX.x, rX.y, rX.z};
}

// Inverse of RotateLocalToWorld -- each per-axis rotation matrix is
// orthonormal, so the inverse of the combined rotation is the same three
// rotations applied in reverse order with negated angles.
inline Vec3 RotateWorldToLocal(const Vec3& world, const Vec3& rotation) {
    Graphics::Matrix4x4 rotXInv = Graphics::Matrix4x4::RotationX(-rotation.x);
    Graphics::Matrix4x4 rotYInv = Graphics::Matrix4x4::RotationY(-rotation.y);
    Graphics::Matrix4x4 rotZInv = Graphics::Matrix4x4::RotationZ(-rotation.z);
    Graphics::Vec4 rX = rotXInv.MultiplyVector(world);
    Vec3 rX3 = {rX.x, rX.y, rX.z};
    Graphics::Vec4 rY = rotYInv.MultiplyVector(rX3);
    Vec3 rY3 = {rY.x, rY.y, rY.z};
    Graphics::Vec4 rZ = rotZInv.MultiplyVector(rY3);
    return {rZ.x, rZ.y, rZ.z};
}

// This box's own world-space vertex that extends farthest along `dir` --
// its "support point" for that direction. Used to approximate a
// physically sensible box-box contact point (see BoxVsBox) without a
// full clipped contact manifold: the true contact for two boxes can be a
// face, edge, or single point, but the midpoint of each box's support
// point toward the other is a good, standard, cheap stand-in that -- 
// crucially -- actually sits ON the touching surface instead of
// somewhere between the two centers.
inline Vec3 SupportPoint(const Vec3& center, const Vec3& axisX, const Vec3& axisY, const Vec3& axisZ, const Vec3& halfExtents, const Vec3& dir) {
    // When an axis doesn't discriminate a single farthest side (its dot
    // with `dir` is ~0 -- e.g. ANY horizontal axis under a purely
    // vertical `dir`, which is exactly a box resting flat on the
    // ground), BOTH of that axis's corners tie for farthest. Contribute
    // 0 (the middle) along that axis instead of arbitrarily picking
    // +halfExtent -- picking +halfExtent unconditionally is what used to
    // pin a resting box's contact point at the SAME fixed corner every
    // single Step, feeding ResolveContact a constant off-center lever
    // arm that spun it in place forever for no visible reason. This is
    // the corner-average-under-ties trick collapsed into one line per
    // axis: contributing 0 for a tied axis is mathematically the average
    // of that axis's two tied corners.
    const float kTieEpsilon = 0.001f;
    float dx = Dot(dir, axisX);
    float dy = Dot(dir, axisY);
    float dz = Dot(dir, axisZ);
    float sx = (std::fabs(dx) < kTieEpsilon) ? 0.0f : (dx > 0.0f ? halfExtents.x : -halfExtents.x);
    float sy = (std::fabs(dy) < kTieEpsilon) ? 0.0f : (dy > 0.0f ? halfExtents.y : -halfExtents.y);
    float sz = (std::fabs(dz) < kTieEpsilon) ? 0.0f : (dz > 0.0f ? halfExtents.z : -halfExtents.z);
    return {
        center.x + axisX.x * sx + axisY.x * sy + axisZ.x * sz,
        center.y + axisX.y * sx + axisY.y * sy + axisZ.y * sz,
        center.z + axisX.z * sx + axisY.z * sy + axisZ.z * sz
    };
}

// =========================================================================
// NARROW-PHASE COLLISION (sphere-sphere, sphere-box, box-box)
// =========================================================================
struct Contact {
    Vec3 normal{0.0f, 1.0f, 0.0f}; // always points from body A toward body B
    float penetration = 0.0f;      // positive = overlapping by this much
    Vec3 point{0.0f, 0.0f, 0.0f};  // approximate world-space contact point -- used to derive rolling/torque response, see World::ResolveContact
};

inline bool SphereVsSphere(const Body& a, const Body& b, Contact& out) {
    Vec3 delta = Subtract(b.position, a.position);
    float dist2 = Dot(delta, delta);
    float radiusSum = a.shape.radius + b.shape.radius;
    if (dist2 >= radiusSum * radiusSum) return false;

    float dist = std::sqrt(dist2);
    out.normal = (dist > 0.0001f) ? Vec3{delta.x / dist, delta.y / dist, delta.z / dist} : Vec3{0.0f, 1.0f, 0.0f};
    out.penetration = radiusSum - dist;

    // Contact point: midpoint of the two surface points along the normal.
    Vec3 surfaceA = { a.position.x + out.normal.x * a.shape.radius, a.position.y + out.normal.y * a.shape.radius, a.position.z + out.normal.z * a.shape.radius };
    Vec3 surfaceB = { b.position.x - out.normal.x * b.shape.radius, b.position.y - out.normal.y * b.shape.radius, b.position.z - out.normal.z * b.shape.radius };
    out.point = { (surfaceA.x + surfaceB.x) * 0.5f, (surfaceA.y + surfaceB.y) * 0.5f, (surfaceA.z + surfaceB.z) * 0.5f };
    return true;
}

inline Vec3 ClosestPointOnBox(const Vec3& point, const Vec3& boxCenter, const Vec3& halfExtents) {
    return {
        (std::max)(boxCenter.x - halfExtents.x, (std::min)(point.x, boxCenter.x + halfExtents.x)),
        (std::max)(boxCenter.y - halfExtents.y, (std::min)(point.y, boxCenter.y + halfExtents.y)),
        (std::max)(boxCenter.z - halfExtents.z, (std::min)(point.z, boxCenter.z + halfExtents.z))
    };
}

// Normal points from the box's surface toward the sphere's center (i.e. a
// "box -> sphere" direction) -- callers combine/flip this to whatever A->B
// convention their two bodies need; see ComputeContact. `boxRotation`
// makes this respect the box's actual current orientation instead of
// always treating it as axis-aligned: the sphere's position is rotated
// into the box's LOCAL space, the existing clamp-to-box logic runs there
// unchanged, and the result is rotated back out to world space.
inline bool SphereVsBox(const Vec3& spherePos, float sphereRadius, const Vec3& boxPos, const Vec3& boxRotation, const Vec3& boxHalfExtents, Contact& out) {
    Vec3 localSpherePos = RotateWorldToLocal(Subtract(spherePos, boxPos), boxRotation);
    Vec3 localClosest = ClosestPointOnBox(localSpherePos, {0.0f, 0.0f, 0.0f}, boxHalfExtents);
    Vec3 worldOffset = RotateLocalToWorld(localClosest, boxRotation);
    Vec3 closest = { boxPos.x + worldOffset.x, boxPos.y + worldOffset.y, boxPos.z + worldOffset.z };

    Vec3 delta = Subtract(spherePos, closest);
    float dist2 = Dot(delta, delta);
    if (dist2 >= sphereRadius * sphereRadius) return false;

    float dist = std::sqrt(dist2);
    out.normal = (dist > 0.0001f) ? Vec3{delta.x / dist, delta.y / dist, delta.z / dist} : Vec3{0.0f, 1.0f, 0.0f};
    out.penetration = sphereRadius - dist;
    out.point = closest; // already the closest point on the box's (rotated) surface -- a solid approximation of the true contact point
    return true;
}

// Oriented-box vs oriented-box, via the standard 15-axis separating-axis
// test (Ericson, "Real-Time Collision Detection"): each box's own 3 face
// normals, plus the 9 cross products of one box's edge axes with the
// other's. This is what makes box collision actually respect rotation --
// a tipped-over or rolling box collides using its TRUE current footprint,
// not the box it would have if it had never rotated -- which is why
// corners used to visibly clip through things: the old AABB-only test
// kept using the ORIGINAL unrotated half-extents no matter how far the
// body had actually spun.
//
// Among the 15 axes, the one with the SMALLEST positive overlap is the
// true separating axis (the minimum-translation direction); that becomes
// the contact normal/penetration. The contact point is then approximated
// as the midpoint between each box's own support point toward the other
// (see SupportPoint) -- not a full clipped manifold, but a properly
// ON-THE-SURFACE point instead of the old "midpoint of the two centers"
// (which, e.g. for a small box resting on a large flat ground box, could
// land nowhere near the actual touching surface -- garbage input for the
// torque/rolling math, which is why tipping/rolling used to look wrong
// even when the box itself wasn't visibly clipping).
inline bool BoxVsBox(const Body& a, const Body& b, Contact& out) {
    Vec3 axA[3] = {
        RotateLocalToWorld({1.0f, 0.0f, 0.0f}, a.rotation),
        RotateLocalToWorld({0.0f, 1.0f, 0.0f}, a.rotation),
        RotateLocalToWorld({0.0f, 0.0f, 1.0f}, a.rotation)
    };
    Vec3 axB[3] = {
        RotateLocalToWorld({1.0f, 0.0f, 0.0f}, b.rotation),
        RotateLocalToWorld({0.0f, 1.0f, 0.0f}, b.rotation),
        RotateLocalToWorld({0.0f, 0.0f, 1.0f}, b.rotation)
    };
    float eA[3] = { a.shape.halfExtents.x, a.shape.halfExtents.y, a.shape.halfExtents.z };
    float eB[3] = { b.shape.halfExtents.x, b.shape.halfExtents.y, b.shape.halfExtents.z };

    Vec3 t = Subtract(b.position, a.position);

    float R[3][3], AbsR[3][3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            R[i][j] = Dot(axA[i], axB[j]);
            AbsR[i][j] = std::fabs(R[i][j]) + 0.0001f; // epsilon guards near-parallel edge-cross axes below
        }
    }
    float tA[3] = { Dot(t, axA[0]), Dot(t, axA[1]), Dot(t, axA[2]) };

    float bestOverlap = 1e30f;
    Vec3 bestAxis{0.0f, 1.0f, 0.0f};
    bool anySeparating = false;

    // Standard SAT early-exit: the moment ANY of the 15 axes proves
    // separation, the boxes can't be overlapping and the caller bails out
    // immediately (see the `if (anySeparating) return false;` after each
    // considerAxis call below). Right up until that happens, bestOverlap/
    // bestAxis track the smallest overlap seen so far -- once all 15
    // axes have been checked without finding a separating one, whichever
    // axis had the smallest overlap IS the true minimum-translation axis.
    auto considerAxis = [&](const Vec3& axis, float signedDist, float ra, float rb) {
        float len2 = Dot(axis, axis);
        if (len2 < 0.000001f) return; // degenerate (near-parallel edge cross) -- skip, another axis will catch it
        float invLen = 1.0f / std::sqrt(len2);
        float dist = std::fabs(signedDist) * invLen;
        float radius = (ra + rb) * invLen;
        float overlap = radius - dist;
        if (overlap <= 0.0f) { anySeparating = true; return; }
        if (overlap < bestOverlap) {
            bestOverlap = overlap;
            float sign = signedDist < 0.0f ? -1.0f : 1.0f;
            bestAxis = { axis.x * invLen * sign, axis.y * invLen * sign, axis.z * invLen * sign };
        }
    };

    // A's 3 face axes.
    for (int i = 0; i < 3; ++i) {
        float ra = eA[i];
        float rb = eB[0] * AbsR[i][0] + eB[1] * AbsR[i][1] + eB[2] * AbsR[i][2];
        considerAxis(axA[i], tA[i], ra, rb);
        if (anySeparating) return false;
    }
    // B's 3 face axes.
    for (int j = 0; j < 3; ++j) {
        float tBj = Dot(t, axB[j]);
        float ra = eA[0] * AbsR[0][j] + eA[1] * AbsR[1][j] + eA[2] * AbsR[2][j];
        float rb = eB[j];
        considerAxis(axB[j], tBj, ra, rb);
        if (anySeparating) return false;
    }
    // 9 edge-cross axes.
    static const int ix[3] = {1, 2, 0};
    static const int iy[3] = {2, 0, 1};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            Vec3 axis = Cross(axA[i], axB[j]);
            float ra = eA[ix[i]] * AbsR[iy[i]][j] + eA[iy[i]] * AbsR[ix[i]][j];
            float rb = eB[ix[j]] * AbsR[i][iy[j]] + eB[iy[j]] * AbsR[i][ix[j]];
            float signedDist = Dot(t, axis);
            considerAxis(axis, signedDist, ra, rb);
            if (anySeparating) return false;
        }
    }

    out.normal = bestAxis;   // already built pointing roughly A -> B via the sign flip in considerAxis
    out.penetration = bestOverlap;

    Vec3 negNormal = { -bestAxis.x, -bestAxis.y, -bestAxis.z };
    Vec3 supportA = SupportPoint(a.position, axA[0], axA[1], axA[2], a.shape.halfExtents, bestAxis);
    Vec3 supportB = SupportPoint(b.position, axB[0], axB[1], axB[2], b.shape.halfExtents, negNormal);
    out.point = { (supportA.x + supportB.x) * 0.5f, (supportA.y + supportB.y) * 0.5f, (supportA.z + supportB.z) * 0.5f };
    return true;
}

// =========================================================================
// GENERAL CONVEX POLYTOPE COLLISION (Hull <-> Hull, Hull <-> Box)
// =========================================================================
// A world-space view of ANY convex polytope (a Box's 8 corners/3 face
// normals/3 edges, or a Hull's real vertices/faces/edges) -- letting
// HullVsBody below run the exact same SAT test regardless of which kind
// of body it's looking at. This is the direct generalization of
// BoxVsBox's 15-axis test above (same idea: face normals + edge cross
// products), just with variable axis counts and vertex-projection
// min/max instead of the box's closed-form half-extent radius, since an
// arbitrary polytope doesn't have a simple "radius along an axis"
// formula the way a box does.
struct Polytope {
    std::vector<Vec3> vertices;
    std::vector<Vec3> faceNormals;
    std::vector<Vec3> edgeDirs;
};

inline Polytope BuildPolytope(const Body& body) {
    Polytope p;
    if (body.shape.type == ShapeType::Box) {
        const Vec3& he = body.shape.halfExtents;
        for (int sx = -1; sx <= 1; sx += 2) {
            for (int sy = -1; sy <= 1; sy += 2) {
                for (int sz = -1; sz <= 1; sz += 2) {
                    Vec3 local = { he.x * sx, he.y * sy, he.z * sz };
                    Vec3 world = RotateLocalToWorld(local, body.rotation);
                    p.vertices.push_back({ body.position.x + world.x, body.position.y + world.y, body.position.z + world.z });
                }
            }
        }
        p.faceNormals.push_back(RotateLocalToWorld({1.0f, 0.0f, 0.0f}, body.rotation));
        p.faceNormals.push_back(RotateLocalToWorld({0.0f, 1.0f, 0.0f}, body.rotation));
        p.faceNormals.push_back(RotateLocalToWorld({0.0f, 0.0f, 1.0f}, body.rotation));
        p.edgeDirs = p.faceNormals; // a box's 3 face normals ARE its 3 unique edge directions
    } else if (body.shape.type == ShapeType::Hull) {
        p.vertices.reserve(body.shape.hull.vertices.size());
        for (const Vec3& local : body.shape.hull.vertices) {
            Vec3 world = RotateLocalToWorld(local, body.rotation);
            p.vertices.push_back({ body.position.x + world.x, body.position.y + world.y, body.position.z + world.z });
        }
        for (const Vec3& n : body.shape.hull.faceNormals) p.faceNormals.push_back(RotateLocalToWorld(n, body.rotation));
        for (const Vec3& e : body.shape.hull.edgeDirs) p.edgeDirs.push_back(RotateLocalToWorld(e, body.rotation));
    }
    return p;
}

// Vertex farthest along `dir` in a polytope's own world-space vertex list
// -- the true support mapping for an arbitrary convex polytope (unlike
// SupportPoint above, which only works for a box's closed-form corners).
inline Vec3 PolytopeSupport(const Polytope& p, const Vec3& dir) {
    if (p.vertices.empty()) return {0.0f, 0.0f, 0.0f};
    float bestDot = -1e30f;
    for (const Vec3& v : p.vertices) bestDot = (std::max)(bestDot, Dot(v, dir));

    // Same fix as SupportPoint above, generalized to an arbitrary vertex
    // list: average EVERY vertex tied (within epsilon) for farthest
    // along `dir`, not just the first one encountered -- a hull resting
    // flat on a face has every vertex of that face tied, and picking
    // only one pins the contact point at a fixed corner every Step.
    const float kTieEpsilon = 0.001f;
    Vec3 sum{0.0f, 0.0f, 0.0f};
    int count = 0;
    for (const Vec3& v : p.vertices) {
        if (Dot(v, dir) >= bestDot - kTieEpsilon) {
            sum.x += v.x; sum.y += v.y; sum.z += v.z;
            count += 1;
        }
    }
    return { sum.x / (float)count, sum.y / (float)count, sum.z / (float)count };
}

// SAT across every face normal of both polytopes plus every pairwise
// cross product of their edge directions -- projecting ALL of each
// polytope's vertices onto each candidate axis (min/max) rather than a
// closed-form radius, since that's the only thing that works uniformly
// for a box's 8 corners AND an arbitrary mesh's N vertices. Same overall
// shape as BoxVsBox: track the axis with the smallest positive overlap
// as the true separating axis; bail out the moment any axis proves
// actual separation.
inline bool PolytopeVsPolytope(const Polytope& polyA, const Polytope& polyB, Vec3 centerA, Vec3 centerB, Contact& out) {
    if (polyA.vertices.empty() || polyB.vertices.empty()) return false;

    float bestOverlap = 1e30f;
    Vec3 bestAxis{0.0f, 1.0f, 0.0f};
    Vec3 t = Subtract(centerB, centerA);

    auto testAxis = [&](Vec3 axis) -> bool { // returns false if this axis proves separation
        float len2 = Dot(axis, axis);
        if (len2 < 0.000001f) return true; // degenerate (near-parallel edge cross) -- skip, another axis will catch it
        float invLen = 1.0f / std::sqrt(len2);
        axis = { axis.x * invLen, axis.y * invLen, axis.z * invLen };

        float minA = 1e30f, maxA = -1e30f;
        for (const Vec3& v : polyA.vertices) { float d = Dot(v, axis); minA = (std::min)(minA, d); maxA = (std::max)(maxA, d); }
        float minB = 1e30f, maxB = -1e30f;
        for (const Vec3& v : polyB.vertices) { float d = Dot(v, axis); minB = (std::min)(minB, d); maxB = (std::max)(maxB, d); }

        if (maxA < minB || maxB < minA) return false; // separated on this axis -- no collision, period
        float overlap = (std::min)(maxA, maxB) - (std::max)(minA, minB);
        if (overlap < bestOverlap) {
            bestOverlap = overlap;
            float sign = Dot(t, axis) < 0.0f ? -1.0f : 1.0f; // orient roughly A -> B
            bestAxis = { axis.x * sign, axis.y * sign, axis.z * sign };
        }
        return true;
    };

    for (const Vec3& n : polyA.faceNormals) if (!testAxis(n)) return false;
    for (const Vec3& n : polyB.faceNormals) if (!testAxis(n)) return false;
    for (const Vec3& ea : polyA.edgeDirs) {
        for (const Vec3& eb : polyB.edgeDirs) {
            if (!testAxis(Cross(ea, eb))) return false;
        }
    }

    out.normal = bestAxis;
    out.penetration = bestOverlap;
    Vec3 negNormal = { -bestAxis.x, -bestAxis.y, -bestAxis.z };
    Vec3 supportA = PolytopeSupport(polyA, bestAxis);
    Vec3 supportB = PolytopeSupport(polyB, negNormal);
    out.point = { (supportA.x + supportB.x) * 0.5f, (supportA.y + supportB.y) * 0.5f, (supportA.z + supportB.z) * 0.5f };
    return true;
}

// The point inside a convex polytope that is guaranteed to be inside it: the mean of its vertices.
inline Vec3 PolytopeCentroid(const Polytope& p) {
    Vec3 c{ 0.0f, 0.0f, 0.0f };
    if (p.vertices.empty()) return c;
    for (const Vec3& v : p.vertices) { c.x += v.x; c.y += v.y; c.z += v.z; }
    const float inv = 1.0f / (float)p.vertices.size();
    return { c.x * inv, c.y * inv, c.z * inv };
}

inline bool HullVsBody(const Body& a, const Body& b, Contact& out) {
    Polytope polyA = BuildPolytope(a);
    Polytope polyB = BuildPolytope(b);
    // The collision axis is oriented from A toward B using the line between the two SHAPES, so it is taken between their own centres, not
    // between the two body origins. A mesh's origin can be anywhere (a floor modelled around (0,0,0) with its geometry 10 m away has
    // its origin 10 m from its surface), and orienting by origins then points the axis the wrong way whenever the other body is between
    // the origin and the surface: the contact then looked like a separating pair, nothing was resisted, and a fast cube drove straight
    // through a wall.
    return PolytopeVsPolytope(polyA, polyB, PolytopeCentroid(polyA), PolytopeCentroid(polyB), out);
}

// Sphere vs an arbitrary convex Hull. Exact when the sphere center ends
// up INSIDE the hull (pushes out along whichever face it's least deep
// past). When the center is OUTSIDE, this approximates using the
// closest HULL VERTEX rather than the true closest surface point (which
// could be on a face or edge) -- correct enough for a ball resting
// against a mesh, but can be slightly off very close to a face's
// interior far from any vertex. A full closest-point-on-convex-hull
// solve (GJK-style) would fix that; out of scope here.
inline bool SphereVsHull(const Vec3& spherePos, float sphereRadius, const Body& hullBody, Contact& out) {
    Vec3 localSphere = RotateWorldToLocal(Subtract(spherePos, hullBody.position), hullBody.rotation);
    const HullData& hull = hullBody.shape.hull;
    if (hull.vertices.empty() || hull.faceNormals.empty()) return false;

    // Inside test: for each face, check the sphere center against ANY
    // vertex on that face's plane. Faces don't store "a point on the
    // plane" directly, so approximate each face's plane point as the
    // hull's centroid-of-vertices projected appropriately -- simpler and
    // just as correct: use the vertex list's own support point for that
    // face normal (the vertex farthest along it) as a guaranteed point
    // on (or defining) that face's plane.
    bool inside = true;
    float leastPenetration = 1e30f;
    Vec3 pushNormal = hull.faceNormals[0];
    for (const Vec3& n : hull.faceNormals) {
        float maxDot = -1e30f;
        for (const Vec3& v : hull.vertices) maxDot = (std::max)(maxDot, Dot(v, n));
        float d = Dot(localSphere, n) - maxDot; // <=0 means on the inner side of this face
        if (d > 0.0f) { inside = false; break; }
        float penetration = -d; // how far inside this face's plane the center is
        if (penetration < leastPenetration) { leastPenetration = penetration; pushNormal = n; }
    }

    Vec3 localNormal;
    float penetration;
    if (inside) {
        localNormal = pushNormal;
        penetration = sphereRadius + leastPenetration;
    } else {
        Vec3 closestVertex = hull.vertices[0];
        float bestDist2 = 1e30f;
        for (const Vec3& v : hull.vertices) {
            Vec3 d = Subtract(localSphere, v);
            float dist2 = Dot(d, d);
            if (dist2 < bestDist2) { bestDist2 = dist2; closestVertex = v; }
        }
        float dist = std::sqrt(bestDist2);
        if (dist >= sphereRadius) return false;
        localNormal = (dist > 0.0001f) ? Vec3{ (localSphere.x - closestVertex.x) / dist, (localSphere.y - closestVertex.y) / dist, (localSphere.z - closestVertex.z) / dist } : hull.faceNormals[0];
        penetration = sphereRadius - dist;
    }

    Vec3 worldNormal = RotateLocalToWorld(localNormal, hullBody.rotation);
    float len = std::sqrt(Dot(worldNormal, worldNormal));
    if (len > 0.0001f) { worldNormal.x /= len; worldNormal.y /= len; worldNormal.z /= len; }
    out.normal = worldNormal;
    out.penetration = penetration;
    out.point = { spherePos.x - worldNormal.x * sphereRadius, spherePos.y - worldNormal.y * sphereRadius, spherePos.z - worldNormal.z * sphereRadius };
    return true;
}

// Dispatches to the right narrow-phase test for whatever shape combination
// `a` and `b` have, always returning a contact normal pointing A -> B.
inline bool ComputeContact(const Body& a, const Body& b, Contact& out) {
    if (a.shape.type == ShapeType::Sphere && b.shape.type == ShapeType::Sphere) {
        return SphereVsSphere(a, b, out);
    }
    if (a.shape.type == ShapeType::Box && b.shape.type == ShapeType::Box) {
        return BoxVsBox(a, b, out);
    }
    if (a.shape.type == ShapeType::Hull && b.shape.type == ShapeType::Hull) {
        return HullVsBody(a, b, out);
    }
    if (a.shape.type == ShapeType::Hull && b.shape.type == ShapeType::Box) {
        return HullVsBody(a, b, out);
    }
    if (a.shape.type == ShapeType::Box && b.shape.type == ShapeType::Hull) {
        return HullVsBody(a, b, out);
    }
    if (a.shape.type == ShapeType::Hull && b.shape.type == ShapeType::Sphere) {
        // SphereVsHull naturally returns a hull->sphere normal, i.e. exactly A->B here.
        return SphereVsHull(b.position, b.shape.radius, a, out);
    }
    if (a.shape.type == ShapeType::Sphere && b.shape.type == ShapeType::Hull) {
        // a is the sphere, b is the hull: SphereVsHull gives hull->sphere (B->A) -- flip it.
        if (!SphereVsHull(a.position, a.shape.radius, b, out)) return false;
        out.normal = { -out.normal.x, -out.normal.y, -out.normal.z };
        return true;
    }
    if (a.shape.type == ShapeType::Box && b.shape.type == ShapeType::Sphere) {
        // SphereVsBox naturally returns a box->sphere normal, i.e. exactly A->B here.
        return SphereVsBox(b.position, b.shape.radius, a.position, a.rotation, a.shape.halfExtents, out);
    }
    // a is the sphere, b is the box: SphereVsBox gives box->sphere (B->A) -- flip it.
    if (!SphereVsBox(a.position, a.shape.radius, b.position, b.rotation, b.shape.halfExtents, out)) return false;
    out.normal = { -out.normal.x, -out.normal.y, -out.normal.z };
    return true;
}

// =========================================================================
// WORLD
// =========================================================================
struct World {
    std::unordered_map<int, Body> bodies;
    int nextBodyId = 1;

    Vec3 gravity{0.0f, -9.81f, 0.0f};

    // --- Quality / dynamic level shifting ---
    QualityLevel quality = QualityLevel::Medium;
    bool manualQuality = false; // true = pinned by SetQuality; AutoAdjustQuality becomes a no-op until re-enabled

    // Active (enabled, non-static) body count thresholds AutoAdjustQuality
    // compares against each Step when not manually pinned. There's no real
    // profiling hook at this layer, so active body count is used as a
    // cheap stand-in for "how expensive is this frame" -- it's this
    // simulation's dominant cost driver anyway (O(n^2) collision checks).
    int lowThreshold = 40;    // >= this many active bodies -> Low
    int mediumThreshold = 20; // >= this many -> Medium
    int highThreshold = 8;    // >= this many -> High; fewer than that -> Ultra

    // --- Touch tracking (for gameplay Collided/IsColliding queries) ---
    // touchingPairs reflects "who's overlapping whom" as of the most
    // recently completed Step() -- that's what IsBodyColliding reads.
    // newCollisions is the subset of those pairs that WEREN'T touching
    // before this Step (i.e. just started) -- the native binding drains
    // this once per Step() to fire each involved GameObject's Collided
    // event exactly once per new touch, not every frame while it lasts.
    std::unordered_set<uint64_t> touchingPairs;
    std::vector<std::pair<int, int>> newCollisions;
    std::unordered_set<uint64_t> _touchedThisStep; // scratch, rebuilt every Step()

    bool IsBodyColliding(int id) const {
        for (uint64_t key : touchingPairs) {
            if ((int)(key >> 32) == id || (int)(key & 0xFFFFFFFFu) == id) return true;
        }
        return false;
    }

    // Rigidly attaches `childId` to `parentId`, capturing their CURRENT relative pose (position in the parent's frame, and orientation as
    // conj(parent) * child). Returns false for an unknown body, a body welded to itself, or a weld that would form a loop (a parent that is
    // itself welded, directly or through a chain, to the child), which would otherwise follow itself forever.
    bool Weld(int childId, int parentId) {
        if (childId == parentId) return false;
        Body* child = GetBody(childId); Body* parent = GetBody(parentId); if (!child || !parent) return false;
        for (int up = parentId, hops = 0; up >= 0 && hops < 1000; ++hops) { if (up == childId) return false; Body* u = GetBody(up); up = u ? u->weldParentId : -1; }
        const RigidMath::Quat pq{ parent->orientation.w, parent->orientation.x, parent->orientation.y, parent->orientation.z };
        const RigidMath::Quat cq{ child->orientation.w, child->orientation.x, child->orientation.y, child->orientation.z };
        const RigidMath::V3 d{ child->position.x - parent->position.x, child->position.y - parent->position.y, child->position.z - parent->position.z };
        const RigidMath::V3 local = RigidMath::Rotate(RigidMath::Conjugate(pq), d);
        const RigidMath::Quat rel = RigidMath::Normalized(RigidMath::Mul(RigidMath::Conjugate(pq), cq));
        child->weldLocalOffset = { local.x, local.y, local.z };
        child->weldLocalOrientation = { rel.w, rel.x, rel.y, rel.z };
        child->weldLocalRotationOffset = Subtract(child->rotation, parent->rotation);
        child->weldParentId = parentId;
        child->invMass = 0.0f;             // kinematic while welded -- same trick SetStatic(true) uses
        child->velocity = { 0.0f, 0.0f, 0.0f };
        child->angularVelocity = { 0.0f, 0.0f, 0.0f };
        return true;
    }

    // Gives every body in a weld chain the id of the chain's root (the body at the top that is not itself welded to anything). A body that
    // is neither welded nor has anything welded to it keeps group 0. Cheap (one pass up each chain), and run once per Step.
    void RefreshWeldGroups() {
        for (auto& pair : bodies) pair.second.weldGroup = 0;
        for (auto& pair : bodies) {
            if (pair.second.weldParentId < 0) continue;
            int root = pair.first; for (int hops = 0; hops < 1000; ++hops) { const Body* r = GetBody(root); if (!r || r->weldParentId < 0) break; root = r->weldParentId; }
            pair.second.weldGroup = root;
            if (Body* r = GetBody(root)) r->weldGroup = root;
        }
    }

    // What AddAutoBody made, for a script to inspect or log.
    struct AutoBodyInfo { int rootId = -1; std::vector<int> partIds; std::string shape; std::string note; };

    // Creates a body whose collision shape is chosen FROM THE MESH, so a script does not have to pick or build a hitbox: a sphere, an
    // oriented box, the convex hull, or, for a mesh that is clearly concave, several convex pieces welded into one body (see AutoFit::Choose
    // for how it decides, by measuring volumes). `triangles` is optional; without it a concave mesh is treated as its convex hull.
    // `triangles` are 0-based vertex index triples. Returns the root body's id, or -1 with `info.note` saying why it failed.
    // The mesh's own coordinates are kept: `position` is where the mesh's origin goes, so a bound visual never shifts, and every body spins
    // about its true balance point (Body::comLocal).
    int AddAutoBody(const std::vector<Vec3>& vertices, const std::vector<std::array<int, 3>>* triangles, Vec3 position, float mass, bool isStatic, AutoBodyInfo& info, const AutoFit::Options& opt = AutoFit::Options()) {
        info = AutoBodyInfo();
        std::vector<Geo::V3> pts; pts.reserve(vertices.size()); for (const Vec3& v : vertices) pts.push_back({ v.x, v.y, v.z });
        std::vector<Geo::Tri> tris; if (triangles) { tris.reserve(triangles->size()); for (const auto& t : *triangles) tris.push_back({ t[0], t[1], t[2] }); }
        const AutoFit::Result r = AutoFit::Choose(pts, tris.empty() ? nullptr : &tris, opt);
        if (r.kind == AutoFit::Kind::Failed) { info.note = r.why; return -1; }
        info.note = r.why;
        auto finish = [&](Body& b, float m, bool st) { b.SetMass(m); b.SetStatic(st); };

        if (r.kind == AutoFit::Kind::Sphere) {
            Body b; b.shape.type = ShapeType::Sphere; b.shape.radius = r.sphereRadius;
            // the sphere's centre is wherever the mesh's is; the body origin stays at the mesh origin, so the balance point is that offset
            b.position = position; b.comLocal = { r.sphereCenter.x, r.sphereCenter.y, r.sphereCenter.z }; finish(b, mass, isStatic);
            info.rootId = AddBody(b); info.partIds = { info.rootId }; info.shape = "sphere"; return info.rootId;
        }
        if (r.kind == AutoFit::Kind::Box || r.kind == AutoFit::Kind::Flat) {
            // An oriented box: a box collider aligned to the mesh's principal axes. The Body's own orientation is the object's, so the box is
            // expressed as a hull of its eight corners (which the engine treats exactly like a box for contact) offset to the mesh origin.
            std::vector<Vec3> corners; corners.reserve(8);
            for (int i = 0; i < 8; ++i) { const float sx = (i & 1) ? 1.0f : -1.0f, sy = (i & 2) ? 1.0f : -1.0f, sz = (i & 4) ? 1.0f : -1.0f;
                const Geo::V3 c = r.box.center + r.box.axis[0] * (sx * r.box.halfExtents.x) + r.box.axis[1] * (sy * r.box.halfExtents.y) + r.box.axis[2] * (sz * r.box.halfExtents.z); corners.push_back({ c.x, c.y, c.z }); }
            Body b; if (!b.shape.BuildHullFrom(corners)) { info.note = "could not build the box collider"; return -1; }
            b.position = position; finish(b, mass, isStatic); SyncCenterOfMass(b);
            info.rootId = AddBody(b); info.partIds = { info.rootId }; info.shape = (r.kind == AutoFit::Kind::Flat) ? "flat" : "box"; return info.rootId;
        }
        if (r.kind == AutoFit::Kind::Hull) {
            Body b; std::vector<Vec3> hv; hv.reserve(r.hullPoints.size()); for (const Geo::V3& v : r.hullPoints) hv.push_back({ v.x, v.y, v.z });
            std::string why; if (!b.shape.BuildHullFrom(hv, &why)) { info.note = why; return -1; }
            b.position = position; finish(b, mass, isStatic);
            info.rootId = AddBody(b); info.partIds = { info.rootId }; info.shape = "hull"; return info.rootId;
        }
        // Compound: one body per convex piece, all welded to the first. Mass is shared by volume so the assembly weighs `mass` in total.
        std::vector<Body> parts; std::vector<float> vols; float totalVol = 0;
        for (const auto& pv : r.pieces) {
            Body b; std::vector<Vec3> hv; hv.reserve(pv.size()); for (const Geo::V3& v : pv) hv.push_back({ v.x, v.y, v.z });
            if (!b.shape.BuildHullFrom(hv)) continue;
            b.position = position; vols.push_back(b.shape.hull.volume); totalVol += b.shape.hull.volume; parts.push_back(b);
        }
        if (parts.empty()) { info.note = "no convex piece could be built"; return -1; }
        for (size_t i = 0; i < parts.size(); ++i) { finish(parts[i], totalVol > 0 ? mass * vols[i] / totalVol : mass / (float)parts.size(), isStatic); info.partIds.push_back(AddBody(parts[i])); }
        info.rootId = info.partIds[0];
        for (size_t i = 1; i < info.partIds.size(); ++i) if (!isStatic) Weld(info.partIds[i], info.rootId);
        info.shape = "compound"; return info.rootId;
    }

    int AddBody(const Body& body) {
        int id = nextBodyId++;
        bodies[id] = body;
        SyncCenterOfMass(bodies[id]);
        return id;
    }

    // A hull body spins about its balance point, which is wherever the hull says it is. This puts the hull's offset on the body, once,
    // when the body joins the world. A box or sphere is symmetric about its origin, so it has none, and a body that already carries an
    // offset (the caller set one) keeps it.
    static void SyncCenterOfMass(Body& b) {
        if (b.shape.type == ShapeType::Hull && b.shape.hull.exact) {
            if (b.comLocal.x == 0.0f && b.comLocal.y == 0.0f && b.comLocal.z == 0.0f) b.comLocal = b.shape.hull.comOffset;
        } else if (b.shape.type != ShapeType::Hull) {
            b.comLocal = { 0.0f, 0.0f, 0.0f };
        }
    }

    void RemoveBody(int id) {
        bodies.erase(id);
    }

    Body* GetBody(int id) {
        auto it = bodies.find(id);
        return it != bodies.end() ? &it->second : nullptr;
    }

    void AutoAdjustQuality() {
        if (manualQuality) return;

        int activeCount = 0;
        for (auto& pair : bodies) {
            if (pair.second.isEnabled && !pair.second.isStatic) activeCount++;
        }

        if (activeCount >= lowThreshold) quality = QualityLevel::Low;
        else if (activeCount >= mediumThreshold) quality = QualityLevel::Medium;
        else if (activeCount >= highThreshold) quality = QualityLevel::High;
        else quality = QualityLevel::Ultra;
    }

    // Advances the simulation by `dt` seconds using however many substeps
    // and collision-resolution iterations the current quality level calls
    // for. Call once per frame/tick with your real frame delta -- the
    // substepping happens internally.
    // The smallest dimension of a body's shape (full width, not half): how thick the thinnest part of it is.
    static float ThinnestDimension(const Body& b) {
        float dim;
        if (b.shape.type == ShapeType::Sphere) dim = 2.0f * b.shape.radius;
        else { const Vec3 h = b.shape.type == ShapeType::Hull ? b.shape.hull.aabbHalfExtents : b.shape.halfExtents; dim = 2.0f * (std::min)(h.x, (std::min)(h.y, h.z)); }
        return dim > 1e-4f ? dim : 1e-4f;
    }

    // How many substeps the fastest dynamic body needs so it cannot jump over anything in one of them. `base` is the quality's own count,
    // which is the floor; the result is capped at 64 so one very fast body cannot stall the frame.
    // A body can skip across a thing only if it moves further than that thing's thickness (or its own, if it is thinner) between two tests.
    // So the allowed travel per substep is a quarter of the THINNEST solid it could meet: its own thickness, or the thinnest other body in the
    // world. Scenes with no thin walls and no fast bodies are unaffected.
    int SubstepsForSpeed(float dt, int base) const {
        float thinnest = 1e30f;                                       // the thinnest body anywhere (a 0.1 wall makes a fast cube step finely)
        for (const auto& pair : bodies) { const Body& o = pair.second; if (o.isEnabled) thinnest = (std::min)(thinnest, ThinnestDimension(o)); }
        int need = base;
        for (const auto& pair : bodies) {
            const Body& b = pair.second;
            if (!b.isEnabled || b.isStatic || b.weldParentId >= 0) continue;
            const float speed = std::sqrt(b.velocity.x * b.velocity.x + b.velocity.y * b.velocity.y + b.velocity.z * b.velocity.z);
            if (!(speed > 0.0f) || !std::isfinite(speed)) continue;
            const float limit = 0.25f * (std::min)(ThinnestDimension(b), thinnest);           // allowed travel per substep
            const int n = (int)std::ceil(speed * dt / limit);
            if (n > need) need = n;
        }
        return (std::min)(need, 64);
    }

    void Step(float dt) {
        AutoAdjustQuality();
        RefreshWeldGroups();
        QualityProfile profile = GetQualityProfile(quality);
        // Fast bodies get more substeps. Collision is tested at the END of each substep, so a body that travels further than the thickness
        // of what it is flying at can land on the far side of it between two tests and never touch it at all (a 12 m/s cube against a 0.1
        // thick wall moves 0.1 m per substep at quality 1: exactly the wall's thickness). The fastest body decides: the substep count is
        // raised until no body moves more than a quarter of its own smallest dimension per substep, up to a cap, so slow scenes cost nothing.
        profile.substeps = (std::max)(profile.substeps, SubstepsForSpeed(dt, profile.substeps));
        float subDt = dt / (float)profile.substeps;

        _touchedThisStep.clear();
        newCollisions.clear();

        for (int s = 0; s < profile.substeps; ++s) {
            Integrate(subDt);
            // Welded children follow their parent EVERY substep, before contacts are found, so a wheel is where the car actually is when its
            // contact with the floor is computed. Moving them once per Step (as this used to) left them up to a whole Step behind their
            // parent, so at high quality (many substeps) the contacts were found on stale geometry and the car bounced instead of settling.
            ApplyWelds(subDt);
            SolveContacts(subDt, profile.iterations);
            ApplyWelds(subDt);          // the solver moved the roots (position correction); bring the children along
            for (auto& pair : bodies) {
                pair.second.force = {0.0f, 0.0f, 0.0f};
                pair.second.torque = {0.0f, 0.0f, 0.0f};
            }
        }

        // Diff this Step's touches against last Step's baseline to find
        // ones that just started, then adopt this Step's set as the new
        // baseline for both the next diff and IsBodyColliding.
        for (uint64_t key : _touchedThisStep) {
            if (touchingPairs.find(key) == touchingPairs.end()) {
                newCollisions.push_back({ (int)(key & 0xFFFFFFFFu), (int)(key >> 32) });
            }
        }
        touchingPairs = _touchedThisStep;

        // Runs once per Step (using the full dt, after every substep has
        // already moved each body's parent as far as it's going this
        // Step) -- see WeldTo/Body::weldParentId for what this is doing
        // and why.
        ApplyWelds(dt);
    }

    // Snaps every welded (kinematic) body onto its parent's CURRENT
    // position/rotation, offset by the relative transform captured at
    // weld time -- the actual mechanism that makes WeldTo feel like a
    // rigid bolt instead of just "immovable". velocity/angularVelocity
    // are back-derived via finite difference so anything else that
    // touches this body mid-ride (a third, non-welded body sliding
    // across it) still gets a physically sensible relative velocity for
    // friction/restitution, instead of reading a stale zero.
    //
    // Chained welds (child welded to a body that's itself welded to a
    // third) lag by one Step for the outermost link, since bodies here
    // are visited in arbitrary map order rather than parent-before-child
    // -- weld everything directly to one root body if that matters.
    // Re-poses every welded child from its parent's CURRENT pose without advancing time and without touching any velocity. Call it after
    // moving or turning a body directly (set position, set rotation, set orientation): the body jumps, and its welded parts must jump with it
    // in the same instant, not lag until the next Step (measured: a rotated compound's pieces were 1.5 units apart for that interval).
    // Parents are posed before their children, so a chain lands correctly in one pass.
    void SyncWelds() {
        std::vector<int> order; order.reserve(bodies.size());
        for (const auto& pair : bodies) if (pair.second.weldParentId >= 0) order.push_back(pair.first);
        auto depth = [&](int id) { int d = 0; for (int cur = id; d < 1000; ++d) { auto it = bodies.find(cur); if (it == bodies.end() || it->second.weldParentId < 0) break; cur = it->second.weldParentId; } return d; };
        std::sort(order.begin(), order.end(), [&](int a, int b) { const int da = depth(a), db = depth(b); return da != db ? da < db : a < b; });
        for (int id : order) {
            Body& child = bodies[id]; Body* parent = GetBody(child.weldParentId); if (!parent) continue;
            const RigidMath::Quat pq{ parent->orientation.w, parent->orientation.x, parent->orientation.y, parent->orientation.z };
            const RigidMath::V3 off = RigidMath::Rotate(pq, { child.weldLocalOffset.x, child.weldLocalOffset.y, child.weldLocalOffset.z });
            child.position = { parent->position.x + off.x, parent->position.y + off.y, parent->position.z + off.z };
            const RigidMath::Quat cq = RigidMath::Normalized(RigidMath::Mul(pq, { child.weldLocalOrientation.w, child.weldLocalOrientation.x, child.weldLocalOrientation.y, child.weldLocalOrientation.z }));
            child.orientation = { cq.w, cq.x, cq.y, cq.z }; child.rotation = QuatToEuler(child.orientation);
        }
    }

    void ApplyWelds(float dt) {
        if (dt <= 0.0f) return;
        for (auto& pair : bodies) {
            Body& child = pair.second;
            if (child.weldParentId < 0) continue;
            Body* parent = GetBody(child.weldParentId);
            if (!parent) { child.weldParentId = -1; continue; } // parent was destroyed -- release the weld instead of leaving it dangling

            // Pose: the parent's orientation times the stored relative rotation, and the offset turned by the parent's rotation. Done with
            // quaternions and the rotation matrix, so any combination of parent turns (all three axes at once) keeps the child rigid.
            const RigidMath::Quat pq{ parent->orientation.w, parent->orientation.x, parent->orientation.y, parent->orientation.z };
            const RigidMath::V3 off = RigidMath::Rotate(pq, { child.weldLocalOffset.x, child.weldLocalOffset.y, child.weldLocalOffset.z });
            const Vec3 newPos = { parent->position.x + off.x, parent->position.y + off.y, parent->position.z + off.z };
            const RigidMath::Quat cq = RigidMath::Normalized(RigidMath::Mul(pq, { child.weldLocalOrientation.w, child.weldLocalOrientation.x, child.weldLocalOrientation.y, child.weldLocalOrientation.z }));

            // Velocity: a point rigidly attached to a moving, turning parent moves at v_parent + w_parent x r. Read from the parent's
            // actual motion rather than differenced from positions and Euler angles, which reported a spin of hundreds of rad/s whenever
            // an angle wrapped from +pi to -pi (measured: 374 rad/s from a parent turning at 1.5).
            child.velocity = { parent->velocity.x + (parent->angularVelocity.y * off.z - parent->angularVelocity.z * off.y),
                               parent->velocity.y + (parent->angularVelocity.z * off.x - parent->angularVelocity.x * off.z),
                               parent->velocity.z + (parent->angularVelocity.x * off.y - parent->angularVelocity.y * off.x) };
            child.angularVelocity = parent->angularVelocity;
            child.position = newPos;
            child.orientation = { cq.w, cq.x, cq.y, cq.z };
            child.rotation = QuatToEuler(child.orientation);
        }
    }

    void Integrate(float dt) {
        for (auto& pair : bodies) {
            Body& b = pair.second;
            if (!b.isEnabled || b.isStatic || b.weldParentId >= 0) continue; // weldParentId >= 0 is kinematic -- ApplyWelds drives it, not forces/gravity

            // Linear
            b.velocity.x += (b.force.x * b.invMass + gravity.x) * dt;
            b.velocity.y += (b.force.y * b.invMass + gravity.y) * dt;
            b.velocity.z += (b.force.z * b.invMass + gravity.z) * dt;

            float damp = (std::max)(0.0f, 1.0f - b.linearDamping);
            b.velocity.x *= damp;
            b.velocity.y *= damp;
            b.velocity.z *= damp;

            // Remember where the balance point is BEFORE the body turns; the body rotates about it, so after the turn the origin is
            // recovered from it. For a body whose balance point is its origin this is exactly the old behaviour.
            const Vec3 comBefore = b.CenterOfMass();
            Vec3 comNow = { comBefore.x + b.velocity.x * dt, comBefore.y + b.velocity.y * dt, comBefore.z + b.velocity.z * dt };

            // Angular -- per-axis, using this body's own moment of inertia
            // (diagonal only, see ComputeInertia). This is what turns
            // ApplyTorque, and the rolling torque ResolveContact derives
            // from friction, into an actual spin that then rotates the
            // bound GameObject once StepPhysics syncs it.
            Vec3 invInertia = ComputeInverseInertia(b);
            b.angularVelocity.x += b.torque.x * invInertia.x * dt;
            b.angularVelocity.y += b.torque.y * invInertia.y * dt;
            b.angularVelocity.z += b.torque.z * invInertia.z * dt;

            float angDamp = (std::max)(0.0f, 1.0f - b.angularDamping);
            b.angularVelocity.x *= angDamp;
            b.angularVelocity.y *= angDamp;
            b.angularVelocity.z *= angDamp;

            // Belt-and-suspenders alongside ComputeInverseInertia's
            // rotationLocked check above: even if angularVelocity is
            // somehow nonzero (e.g. it was spinning right when locked
            // happened this same substep), rotation itself never moves.
            //
            // Integrates the QUATERNION (exact for multi-axis tumbling,
            // see the comment block above Quaternion's definition), then
            // re-derives the Euler `rotation` every other system in this
            // file actually reads from it. Never integrate `rotation`
            // directly -- that's the drift bug this whole struct exists
            // to fix.
            if (!b.rotationLocked) {
                b.orientation = QuatIntegrate(b.orientation, b.angularVelocity, dt);
                b.rotation = QuatToEuler(b.orientation);
            }
            b.SetCenterOfMass(comNow);       // origin = balance point minus the (now rotated) offset
        }
    }

    // =====================================================================
    // CONTACT RESOLUTION
    // =====================================================================
    // Per substep: find every touching pair ONCE, give each a contact patch (up to four points for a face contact), then run the
    // sequential-impulse solver over those same contacts for `iterations` sweeps, then correct any remaining overlap by moving
    // positions only. See contact_solver.hpp for why each part exists, and what the old per-contact "one impulse and move on" did wrong.

    // A pair's solver impulses from the previous substep, kept so the next one starts from them (warm start) instead of from zero. A
    // resting stack is then already almost solved when the step begins, which is what lets it settle and stay settled.
    struct CachedPoint { float n = 0, t0 = 0, t1 = 0; Vec3 position; };
    std::unordered_map<uint64_t, std::vector<CachedPoint>> _contactCache;

    // The contact patch for one pair, as world-space points with a depth each. Sphere pairs have one point; box and hull pairs get a
    // manifold clipped from the SAT axis; a pair the manifold cannot resolve falls back to the single SAT point.
    static bool MakeManifold(const Body& a, const Body& b, const Contact& sat, std::vector<ContactSolver::Point>& pts) {
        pts.clear();
        const bool aRound = a.shape.type == ShapeType::Sphere, bRound = b.shape.type == ShapeType::Sphere;
        if (!aRound && !bRound) {
            Manifold::Poly pa, pb; PolyFromBody(a, pa); PolyFromBody(b, pb);
            Manifold::Result r;
            if (Manifold::Build(pa, pb, { sat.normal.x, sat.normal.y, sat.normal.z }, false, sat.penetration, r) && !r.points.empty()) {
                for (const auto& p : r.points) { ContactSolver::Point q; q.position = p.position; q.depth = p.depth; pts.push_back(q); }
                return true;
            }
        }
        ContactSolver::Point q; q.position = { sat.point.x, sat.point.y, sat.point.z }; q.depth = sat.penetration; pts.push_back(q);
        return true;
    }
    static void PolyFromBody(const Body& body, Manifold::Poly& out) {
        const RigidMath::M3 R = RigidMath::ToMatrix({ body.orientation.w, body.orientation.x, body.orientation.y, body.orientation.z });
        const RigidMath::V3 pos{ body.position.x, body.position.y, body.position.z };
        out.vertices.clear(); out.faces.clear();
        if (body.shape.type == ShapeType::Hull && !body.shape.hull.faces.empty()) {
            for (const Vec3& v : body.shape.hull.vertices) out.vertices.push_back(pos + R * RigidMath::V3{ v.x, v.y, v.z });
            out.faces = body.shape.hull.faces;
        } else {
            const Vec3 h = body.shape.type == ShapeType::Hull ? body.shape.hull.aabbHalfExtents : body.shape.halfExtents;
            for (int i = 0; i < 8; ++i) out.vertices.push_back(pos + R * RigidMath::V3{ (i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z });
            out.faces = { { 0, 4, 6, 2 }, { 1, 3, 7, 5 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 2, 3, 1 }, { 4, 5, 7, 6 } };
        }
    }
    // The solver's view of a body. A body that has others welded to it (directly or through a chain) is solved as ONE rigid assembly: its
    // mass is the sum of all parts, it pivots about the assembly's combined balance point, and its inertia is the parts' tensors moved to
    // that point (parallel-axis theorem, assembly.hpp). Without this a welded wheel's contact with the floor pushes nothing, and the car
    // sinks until the chassis lands on the floor.
    ContactSolver::Body ToSolverBody(int id, const Body& b) const {
        ContactSolver::Body s;
        s.restitution = b.restitution; s.friction = b.friction;
        s.velocity = { b.velocity.x, b.velocity.y, b.velocity.z };
        s.angularVelocity = { b.angularVelocity.x, b.angularVelocity.y, b.angularVelocity.z };
        const bool kinematic = b.isStatic || b.weldParentId >= 0;
        if (kinematic) { const Vec3 c = b.CenterOfMass(); s.position = { c.x, c.y, c.z }; s.invMass = 0.0f; s.invInertiaWorld = RigidMath::Zero3(); return s; }
        std::vector<Assembly::Part> parts; partsOf(id, parts);
        if (parts.size() > 1) {
            const Assembly::Total t = Assembly::Combine(parts);
            if (t.mass > 0.0f) { s.position = t.com; s.invMass = 1.0f / t.mass; s.invInertiaWorld = b.rotationLocked ? RigidMath::Zero3() : t.invInertiaWorld; return s; }
        }
        // a lone body: its own balance point (the origin for a sphere or box, the hull's offset for a mesh), mass and inertia
        const Vec3 c = b.CenterOfMass(); s.position = { c.x, c.y, c.z };
        s.invMass = b.invMass;
        const Vec3 inv = ComputeInverseInertia(b);
        s.invInertiaWorld = (s.invMass > 0.0f) ? RigidMath::WorldInverseInertia({ b.orientation.w, b.orientation.x, b.orientation.y, b.orientation.z }, { inv.x, inv.y, inv.z }) : RigidMath::Zero3();
        return s;
    }
    // This body and every body welded under it, as parts for Assembly::Combine. A welded part's own `invMass` is 0 (that is how it is made
    // kinematic), so its mass comes from `mass`.
    void partsOf(int rootId, std::vector<Assembly::Part>& out) const {
        for (const auto& pair : bodies) {
            const Body& q = pair.second; int top = pair.first; bool under = pair.first == rootId;
            if (!under) { int cur = pair.first; for (int hops = 0; hops < 1000; ++hops) { auto it = bodies.find(cur); if (it == bodies.end() || it->second.weldParentId < 0) break; cur = it->second.weldParentId; if (cur == rootId) { under = true; break; } } }
            (void)top; if (!under) continue;
            if (q.isStatic || q.mass <= 0.0f) continue;
            Assembly::Part part; part.mass = q.mass; const Vec3 c = q.CenterOfMass(); part.com = { c.x, c.y, c.z };
            part.orientation = { q.orientation.w, q.orientation.x, q.orientation.y, q.orientation.z };
            const Vec3 I = ComputeInertia(q.shape, q.mass); part.inertiaLocalDiag = RigidMath::Diagonal({ I.x, I.y, I.z });
            out.push_back(part);
        }
    }
    // The body whose motion a contact on `id` actually changes: itself, or the root of the weld chain it belongs to.
    int SolveRoot(int id) const {
        int cur = id; for (int hops = 0; hops < 1000; ++hops) { auto it = bodies.find(cur); if (it == bodies.end() || it->second.weldParentId < 0) break; cur = it->second.weldParentId; }
        return cur;
    }

    void SolveContacts(float dt, int iterations) {
        // 1. broad + narrow phase: which pairs touch, and where
        std::vector<int> ids; ids.reserve(bodies.size());
        for (auto& pair : bodies) ids.push_back(pair.first);
        std::sort(ids.begin(), ids.end());                       // a fixed order, so a simulation replays identically

        std::vector<ContactSolver::Body> sb; std::vector<int> bodyId; std::unordered_map<int, int> index;
        std::vector<ContactSolver::Contact> contacts; std::vector<uint64_t> contactKey;
        auto slot = [&](int id) { auto it = index.find(id); if (it != index.end()) return it->second; const int k = (int)sb.size(); index[id] = k; sb.push_back(ToSolverBody(id, bodies[id])); bodyId.push_back(id); return k; };

        for (size_t i = 0; i < ids.size(); ++i) {
            Body* a = GetBody(ids[i]); if (!a || !a->isEnabled) continue;
            for (size_t j = i + 1; j < ids.size(); ++j) {
                Body* b = GetBody(ids[j]); if (!b || !b->isEnabled) continue;
                if (!ShouldCollide(*a, *b, ids[i], ids[j])) continue;
                Contact sat; if (!ComputeContact(*a, *b, sat)) continue;
                _touchedThisStep.insert(PairKey(ids[i], ids[j]));
                // A welded part moves with its root, so a contact on it is a contact on the root. The point stays where it is in the world.
                const int rootA = SolveRoot(ids[i]), rootB = SolveRoot(ids[j]);
                if (rootA == rootB) continue;                                              // both are parts of one assembly: no force between them
                const Body& ra = bodies[rootA]; const Body& rb = bodies[rootB];
                if (ra.isStatic && rb.isStatic) continue;                                 // two immovable bodies: touching is recorded, nothing to solve
                if (ra.invMass <= 0.0f && rb.invMass <= 0.0f && ra.weldParentId < 0 && rb.weldParentId < 0) continue;
                ContactSolver::Contact c; c.a = slot(rootA); c.b = slot(rootB);
                c.normal = { sat.normal.x, sat.normal.y, sat.normal.z };
                c.friction = (std::min)(a->friction, b->friction); c.restitution = (std::min)(a->restitution, b->restitution);        // the parts that actually touch, not the roots
                MakeManifold(*a, *b, sat, c.points);
                // warm start: reuse last substep's impulses for points that are still near where they were
                const uint64_t key = PairKey(ids[i], ids[j]); auto cached = _contactCache.find(key);        // keyed by the parts, so each wheel keeps its own warm start
                if (cached != _contactCache.end()) for (auto& p : c.points) {
                    float best = 0.04f * 0.04f; const CachedPoint* hit = nullptr;
                    for (const CachedPoint& q : cached->second) { const float d2 = RigidMath::Len2(p.position - RigidMath::V3{ q.position.x, q.position.y, q.position.z }); if (d2 < best) { best = d2; hit = &q; } }
                    if (hit) { p.normalImpulse = hit->n; p.tangentImpulse[0] = hit->t0; p.tangentImpulse[1] = hit->t1; } }
                contacts.push_back(std::move(c)); contactKey.push_back(key);
            }
        }
        if (contacts.empty()) { _contactCache.clear(); return; }
        std::vector<Vec3> sbStart(sb.size()); for (size_t k = 0; k < sb.size(); ++k) sbStart[k] = { sb[k].position.x, sb[k].position.y, sb[k].position.z };

        // 2. solve: velocities first (warm start, then iterate), positions last. Positions never change a velocity.
        ContactSolver::Tuning tune;
        ContactSolver::Prepare(sb, contacts, dt, tune, true);
        // Sweeps: three per configured iteration, but never fewer than eight. A single sweep over a multi-point contact applies a large
        // impulse at one point before the others have balanced it, which momentarily returns too much energy (measured: +24% for a
        // perfectly elastic two-point impact after one sweep, 0.00% after four). Eight is where every case measured here has converged.
        const int sweeps = (std::max)(8, (std::max)(1, iterations) * 3);
        for (int it = 0; it < sweeps; ++it) ContactSolver::SolveVelocity(sb, contacts);
        ContactSolver::Finish(sb, contacts);          // an impact may not return more energy than it received (see ContactSolver::Finish)
        for (int it = 0; it < (std::max)(1, iterations); ++it) ContactSolver::SolvePosition(sb, contacts, tune);

        // 3. write back, and remember each point's impulses for the next substep
        for (size_t k = 0; k < sb.size(); ++k) {
            Body& body = bodies[bodyId[k]]; if (body.isStatic || body.weldParentId >= 0) continue;
            body.velocity = { sb[k].velocity.x, sb[k].velocity.y, sb[k].velocity.z };
            body.angularVelocity = { sb[k].angularVelocity.x, sb[k].angularVelocity.y, sb[k].angularVelocity.z };
            // The solver moved the balance point of what it solved: the body's own for a lone body, the combined point for an assembly.
            // Move the body by that CHANGE. (Placing the body's own centre at the solver's position is only right for a lone body; for an
            // assembly the two points differ by the offset between the root and the combined balance point, and doing it that way pushed the
            // whole car down by that offset every substep, which held a welded car permanently 74 mm into the floor.)
            const Vec3 was = sbStart[k];
            body.position = { body.position.x + (sb[k].position.x - was.x), body.position.y + (sb[k].position.y - was.y), body.position.z + (sb[k].position.z - was.z) };
        }
        _contactCache.clear();
        for (size_t k = 0; k < contacts.size(); ++k) { auto& v = _contactCache[contactKey[k]]; for (const auto& p : contacts[k].points) { CachedPoint q; q.n = p.normalImpulse; q.t0 = p.tangentImpulse[0]; q.t1 = p.tangentImpulse[1]; q.position = { p.position.x, p.position.y, p.position.z }; v.push_back(q); } }
    }
};

// =========================================================================
// PREDICTION
// =========================================================================
// Predicts where a body would be after `dt` seconds under its current
// velocity/force/gravity, WITHOUT mutating it or resolving any collisions
// -- useful for trajectory previews, AI lookahead, or a cheap swept check
// (see PredictImpact below).
inline Vec3 PredictPosition(const Body& body, const Vec3& gravity, float dt) {
    if (body.isStatic) return body.position;

    Vec3 predictedVel = {
        body.velocity.x + (body.force.x * body.invMass + gravity.x) * dt,
        body.velocity.y + (body.force.y * body.invMass + gravity.y) * dt,
        body.velocity.z + (body.force.z * body.invMass + gravity.z) * dt
    };
    return {
        body.position.x + predictedVel.x * dt,
        body.position.y + predictedVel.y * dt,
        body.position.z + predictedVel.z * dt
    };
}

struct PredictedImpact {
    bool willCollide = false;
    float timeToImpact = 0.0f;
    Vec3 position{0.0f, 0.0f, 0.0f}; // predicted position at impact (or at the end of dt if no impact found)
};

// Samples a body's predicted path over `samples` steps across `dt` seconds
// against `target`'s CURRENT shape/position, and reports the first sample
// (if any) that overlaps it. This is a sampled approximation, not true
// continuous-collision root-finding -- fast, and plenty for gameplay
// warnings ("is the ball about to hit the wall?") or simple AI decisions.
// Operates on a scratch copy, so it never mutates `body` or `target`.
inline PredictedImpact PredictImpact(Body body, const Body& target, const Vec3& gravity, float dt, int samples = 8) {
    PredictedImpact result;
    if (samples < 1) samples = 1;
    float step = dt / (float)samples;

    for (int i = 1; i <= samples; ++i) {
        Vec3 nextPos = PredictPosition(body, gravity, step);
        body.velocity.x += (body.force.x * body.invMass + gravity.x) * step;
        body.velocity.y += (body.force.y * body.invMass + gravity.y) * step;
        body.velocity.z += (body.force.z * body.invMass + gravity.z) * step;
        body.position = nextPos;

        Contact c;
        if (ComputeContact(body, target, c)) {
            result.willCollide = true;
            result.timeToImpact = step * (float)i;
            result.position = nextPos;
            return result;
        }
    }

    result.position = body.position;
    return result;
}

} // namespace Physics

#endif
