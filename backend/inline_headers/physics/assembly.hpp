// =========================================================================
// inline_headers/physics/assembly.hpp : mass, balance point and inertia of several rigid parts treated as one body
// =========================================================================
// A body welded to another is not a separate body any more, it is a PART of the one it is welded to. When a wheel touches the floor, the
// whole car has to feel it, and the car's resistance to being pushed and turned is that of all its parts together, not the chassis alone.
// This adds up the parts: total mass, the combined balance point, and the combined inertia tensor about it, using the parallel-axis theorem
//     I_total = sum over parts of ( R I_part R^T  +  m ( |d|^2 E - d d^T ) )       d = part's balance point - assembly's balance point
// with R the part's own rotation and E the identity. All in the WORLD frame, which is where the solver works.
#ifndef PHYSICS_ASSEMBLY_HPP
#define PHYSICS_ASSEMBLY_HPP

#include "rigid_math.hpp"
#include <vector>

namespace Assembly {
using namespace RigidMath;

struct Part {
    float mass = 0;                // 0 or less = contributes nothing (an immovable or massless part)
    V3 com;                        // balance point, world
    M3 inertiaLocalDiag;           // diagonal inertia about the part's own balance point, in the part's axes (store Diagonal(Ixx, Iyy, Izz))
    Quat orientation;              // the part's rotation
};

struct Total {
    float mass = 0;
    V3 com;
    M3 inertiaWorld = Zero3();     // about `com`
    M3 invInertiaWorld = Zero3();  // its inverse; zero if the assembly has no mass or the tensor is singular
};

inline float Det3(const M3& A) { return A.m[0][0] * (A.m[1][1] * A.m[2][2] - A.m[1][2] * A.m[2][1]) - A.m[0][1] * (A.m[1][0] * A.m[2][2] - A.m[1][2] * A.m[2][0]) + A.m[0][2] * (A.m[1][0] * A.m[2][1] - A.m[1][1] * A.m[2][0]); }
inline bool Invert3(const M3& A, M3& out) {
    const float det = Det3(A); if (!(std::fabs(det) > 1e-20f)) return false;
    out.m[0][0] = (A.m[1][1] * A.m[2][2] - A.m[1][2] * A.m[2][1]) / det; out.m[0][1] = (A.m[0][2] * A.m[2][1] - A.m[0][1] * A.m[2][2]) / det; out.m[0][2] = (A.m[0][1] * A.m[1][2] - A.m[0][2] * A.m[1][1]) / det;
    out.m[1][0] = (A.m[1][2] * A.m[2][0] - A.m[1][0] * A.m[2][2]) / det; out.m[1][1] = (A.m[0][0] * A.m[2][2] - A.m[0][2] * A.m[2][0]) / det; out.m[1][2] = (A.m[0][2] * A.m[1][0] - A.m[0][0] * A.m[1][2]) / det;
    out.m[2][0] = (A.m[1][0] * A.m[2][1] - A.m[1][1] * A.m[2][0]) / det; out.m[2][1] = (A.m[0][1] * A.m[2][0] - A.m[0][0] * A.m[2][1]) / det; out.m[2][2] = (A.m[0][0] * A.m[1][1] - A.m[0][1] * A.m[1][0]) / det;
    return true;
}

inline Total Combine(const std::vector<Part>& parts) {
    Total t; V3 weighted{ 0, 0, 0 };
    for (const Part& p : parts) if (p.mass > 0) { t.mass += p.mass; weighted += p.com * p.mass; }
    if (!(t.mass > 0)) return t;
    t.com = weighted * (1.0f / t.mass);
    for (const Part& p : parts) {
        if (!(p.mass > 0)) continue;
        const M3 R = ToMatrix(p.orientation); const M3 own = R * p.inertiaLocalDiag * R.Transposed();
        const V3 d = p.com - t.com; const float d2 = Dot(d, d);
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) {
            const float di = i == 0 ? d.x : i == 1 ? d.y : d.z, dj = j == 0 ? d.x : j == 1 ? d.y : d.z;
            t.inertiaWorld.m[i][j] += own.m[i][j] + p.mass * ((i == j ? d2 : 0.0f) - di * dj);
        }
    }
    if (!Invert3(t.inertiaWorld, t.invInertiaWorld)) t.invInertiaWorld = Zero3();
    return t;
}

} // namespace Assembly
#endif
