// =========================================================================
// inline_headers/physics/rigid_math.hpp : the maths the contact solver stands on
// =========================================================================
// A 3x3 matrix, rotation from a quaternion, and the WORLD-frame inverse inertia tensor.
//
// Why this exists: a body's inertia is diagonal only in its OWN axes (a box's Ixx, Iyy, Izz about its faces). The old solver
// multiplied that diagonal straight into WORLD-space torques and impulses, which is only right while the body is unrotated. For
// any tilted body it weights each world axis by the wrong resistance, so impulses at a contact spin the body the wrong way and
// can add energy. The correct operation is   Iinv_world = R * Iinv_local * R^T   with R the body's rotation matrix.
//
// Convention: identical to the rest of physics.hpp. Quaternions are (w, x, y, z); a rotation maps local to world; the Euler
// angles in Body::rotation compose as Rx * Ry * Rz (Z first). R(q) below is the matrix of that same rotation, checked against
// RotateLocalToWorld in tests/physics/rigid_math_test.
#ifndef PHYSICS_RIGID_MATH_HPP
#define PHYSICS_RIGID_MATH_HPP

#include <cmath>
#include <cstdint>

namespace RigidMath {

struct V3 { float x = 0, y = 0, z = 0; };
inline V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V3 operator-(V3 a) { return { -a.x, -a.y, -a.z }; }
inline V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline V3 operator*(float s, V3 a) { return a * s; }
inline V3& operator+=(V3& a, V3 b) { a.x += b.x; a.y += b.y; a.z += b.z; return a; }
inline V3& operator-=(V3& a, V3 b) { a.x -= b.x; a.y -= b.y; a.z -= b.z; return a; }
inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline float Len2(V3 a) { return Dot(a, a); }
inline float Len(V3 a) { return std::sqrt(Dot(a, a)); }
inline V3 Normalized(V3 a) { const float l = Len(a); return l > 1e-20f ? a * (1.0f / l) : V3{ 0, 0, 0 }; }
inline bool Finite(V3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

// Row-major 3x3: m[row][col].
struct M3 {
    float m[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    V3 operator*(V3 v) const { return { m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z, m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z, m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z }; }
    M3 Transposed() const { M3 t; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) t.m[i][j] = m[j][i]; return t; }
    V3 Column(int c) const { return { m[0][c], m[1][c], m[2][c] }; }
};
inline M3 operator*(const M3& a, const M3& b) { M3 r; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) { float s = 0; for (int k = 0; k < 3; ++k) s += a.m[i][k] * b.m[k][j]; r.m[i][j] = s; } return r; }
inline M3 Zero3() { M3 z; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) z.m[i][j] = 0; return z; }
inline M3 Diagonal(V3 d) { M3 r = Zero3(); r.m[0][0] = d.x; r.m[1][1] = d.y; r.m[2][2] = d.z; return r; }

struct Quat { float w = 1, x = 0, y = 0, z = 0; };

// Rotation matrix of a unit quaternion (local -> world).
inline M3 ToMatrix(const Quat& q) {
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z, xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z, wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    M3 r;
    r.m[0][0] = 1 - 2 * (yy + zz); r.m[0][1] = 2 * (xy - wz);     r.m[0][2] = 2 * (xz + wy);
    r.m[1][0] = 2 * (xy + wz);     r.m[1][1] = 1 - 2 * (xx + zz); r.m[1][2] = 2 * (yz - wx);
    r.m[2][0] = 2 * (xz - wy);     r.m[2][1] = 2 * (yz + wx);     r.m[2][2] = 1 - 2 * (xx + yy);
    return r;
}
inline Quat Mul(const Quat& a, const Quat& b) { return { a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w }; }
inline Quat Normalized(const Quat& q) { const float l = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z); if (!(l > 1e-8f)) return {}; const float i = 1.0f / l; return { q.w * i, q.x * i, q.y * i, q.z * i }; }
inline Quat Conjugate(const Quat& q) { return { q.w, -q.x, -q.y, -q.z }; }
inline V3 Rotate(const Quat& q, V3 v) { return ToMatrix(q) * v; }

// Quaternion from a rotation matrix (Shepperd's method: always divides by the largest of four terms, so it is stable everywhere).
inline Quat FromMatrix(const M3& r) {
    Quat q; const float tr = r.m[0][0] + r.m[1][1] + r.m[2][2];
    if (tr > 0) { const float s = std::sqrt(tr + 1.0f) * 2; q.w = 0.25f * s; q.x = (r.m[2][1] - r.m[1][2]) / s; q.y = (r.m[0][2] - r.m[2][0]) / s; q.z = (r.m[1][0] - r.m[0][1]) / s; }
    else if (r.m[0][0] > r.m[1][1] && r.m[0][0] > r.m[2][2]) { const float s = std::sqrt(1.0f + r.m[0][0] - r.m[1][1] - r.m[2][2]) * 2; q.w = (r.m[2][1] - r.m[1][2]) / s; q.x = 0.25f * s; q.y = (r.m[0][1] + r.m[1][0]) / s; q.z = (r.m[0][2] + r.m[2][0]) / s; }
    else if (r.m[1][1] > r.m[2][2]) { const float s = std::sqrt(1.0f + r.m[1][1] - r.m[0][0] - r.m[2][2]) * 2; q.w = (r.m[0][2] - r.m[2][0]) / s; q.x = (r.m[0][1] + r.m[1][0]) / s; q.y = 0.25f * s; q.z = (r.m[1][2] + r.m[2][1]) / s; }
    else { const float s = std::sqrt(1.0f + r.m[2][2] - r.m[0][0] - r.m[1][1]) * 2; q.w = (r.m[1][0] - r.m[0][1]) / s; q.x = (r.m[0][2] + r.m[2][0]) / s; q.y = (r.m[1][2] + r.m[2][1]) / s; q.z = 0.25f * s; }
    return Normalized(q);
}

// Inverse inertia in the WORLD frame: R * diag(invLocal) * R^T. A zero component stays zero (an immovable or locked axis).
inline M3 WorldInverseInertia(const Quat& orientation, V3 invInertiaLocal) {
    const M3 R = ToMatrix(orientation);
    return R * Diagonal(invInertiaLocal) * R.Transposed();
}

// Angle-axis small rotation: q' = normalize(q + 0.5 * (omega, 0) * q * dt). Same update physics.hpp's QuatIntegrate uses.
inline Quat Integrate(const Quat& q, V3 omega, float dt) {
    const Quat w{ 0, omega.x, omega.y, omega.z }; const Quat d = Mul(w, q);
    return Normalized({ q.w + d.w * 0.5f * dt, q.x + d.x * 0.5f * dt, q.y + d.y * 0.5f * dt, q.z + d.z * 0.5f * dt });
}


// ---------------------------------------------------------------------------------------------------------------
// Euler <-> quaternion, matching the ENGINE's rotation (what RotateLocalToWorld, the renderer and every script see).
// ---------------------------------------------------------------------------------------------------------------
// The engine turns a local vector by the angles (x, y, z) as Rx * Ry * Rz with Z applied first, using the renderer's
// row-vector matrices. That is the textbook X and Z rotations but a Y rotation of the OPPOSITE sense. physics.hpp's older
// QuatFromEuler built the quaternion from textbook formulas for all three, so Body::orientation (integrated every step) and
// Body::rotation (read by collision and drawing) described different rotations whenever there was a Y component. A body
// spinning about world Y after being tilted wandered over the whole sphere instead of sweeping a cone.
// The fix is one sign: the quaternion for the engine's rotation is the textbook one for (x, -y, z). Measured against
// RotateLocalToWorld over 500 random angle triples that has zero matrix error and no other sign choice does.
inline Quat FromEngineEuler(V3 a) {
    const float hx = a.x * 0.5f, hy = -a.y * 0.5f, hz = a.z * 0.5f;                  // note -y
    const Quat qx{ std::cos(hx), std::sin(hx), 0, 0 }, qy{ std::cos(hy), 0, std::sin(hy), 0 }, qz{ std::cos(hz), 0, 0, std::sin(hz) };
    return Normalized(Mul(Mul(qx, qy), qz));
}
// Inverse. Returns the angles in the engine's convention with y in [-pi/2, pi/2]. At y = +/-pi/2 (gimbal lock) x and z are the same
// rotation, so everything is folded into x and z is 0.
inline V3 ToEngineEuler(const Quat& q) {
    const M3 R = ToMatrix(q);
    // For Rx(a) * Ry(b) * Rz(c):  R02 = sin b,  R12 = -sin a cos b,  R22 = cos a cos b,  R01 = -cos b sin c,  R00 = cos b cos c.
    // The middle angle comes from atan2(sin b, cos b) with cos b = hypot(R00, R01), NOT asin(R02): asin loses almost all its
    // precision as R02 nears +/-1 (a float's asin there is only good to about its square root's worth of digits), which is exactly
    // the gimbal-lock region where this matters most.
    const float cb = std::sqrt(R.m[0][0] * R.m[0][0] + R.m[0][1] * R.m[0][1]);
    const float by = std::atan2(R.m[0][2], cb);
    float ax, cz;
    if (cb > 1e-4f) { ax = std::atan2(-R.m[1][2], R.m[2][2]); cz = std::atan2(-R.m[0][1], R.m[0][0]); }
    else {          // gimbal lock: x and z turn about the same axis, so put it all in x and leave z at 0
        cz = 0; ax = (R.m[0][2] > 0) ? std::atan2(R.m[1][0], R.m[1][1]) : std::atan2(-R.m[1][0], R.m[1][1]);
    }
    return { ax, -by, cz };
}

} // namespace RigidMath
#endif
