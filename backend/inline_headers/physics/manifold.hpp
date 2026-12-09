// =========================================================================
// inline_headers/physics/manifold.hpp : contact points for two convex polytopes
// =========================================================================
// The SAT test in physics.hpp finds the axis of least overlap. That tells you WHERE the bodies are penetrating along one
// direction, but a resting box does not touch a floor at one point, it touches along a whole face. Giving the solver one averaged
// point means the lever arm changes every step and a resting body gets a torque that tips and shakes it. A manifold gives the solver
// the real contact patch (up to four points) so the support is stable.
//
// Method (reference/incident face clipping), for any two convex polytopes given as vertices + faces:
//   1. take the separating axis found by SAT (pointing from A to B);
//   2. the REFERENCE face is the face of one body whose outward normal is most aligned with the axis; the INCIDENT face is the face
//      of the other body most anti-aligned with it;
//   3. clip the incident face's polygon against the side planes of the reference face (Sutherland-Hodgman);
//   4. keep the clipped points that lie on or below the reference face, each with its own penetration depth;
//   5. if more than four remain, keep the four that span the largest area (deepest point first), so the patch stays stable and cheap.
// Edge-edge contacts (the axis is the cross product of two edges) reduce to the single closest point between the two edges.
#ifndef PHYSICS_MANIFOLD_HPP
#define PHYSICS_MANIFOLD_HPP

#include "rigid_math.hpp"
#include <vector>
#include <cmath>
#include <algorithm>

namespace Manifold {
using RigidMath::V3;
using namespace RigidMath;

// A convex polytope in WORLD space. `faces` index into `vertices`, counter-clockwise seen from outside.
struct Poly {
    std::vector<V3> vertices;
    std::vector<std::vector<int>> faces;
};

struct Point { V3 position; float depth; };             // position is on the incident surface; depth > 0 means overlapping
struct Result { V3 normal; std::vector<Point> points; bool edgeEdge = false; };

inline V3 FaceNormal(const Poly& p, const std::vector<int>& f) {
    // Newell's method: robust for any planar polygon, including slightly non-planar ones and concave-looking triangulations.
    V3 n{ 0, 0, 0 };
    for (size_t i = 0; i < f.size(); ++i) { const V3 a = p.vertices[f[i]], b = p.vertices[f[(i + 1) % f.size()]]; n.x += (a.y - b.y) * (a.z + b.z); n.y += (a.z - b.z) * (a.x + b.x); n.z += (a.x - b.x) * (a.y + b.y); }
    return Normalized(n);
}
inline V3 FaceCenter(const Poly& p, const std::vector<int>& f) { V3 c{ 0, 0, 0 }; for (int i : f) c += p.vertices[i]; return c * (1.0f / (float)f.size()); }

// Index of the face whose outward normal is most aligned with `dir`.
inline int MostAlignedFace(const Poly& p, V3 dir) {
    int best = -1; float bd = -2.0f;
    for (size_t i = 0; i < p.faces.size(); ++i) { const float d = Dot(FaceNormal(p, p.faces[i]), dir); if (d > bd) { bd = d; best = (int)i; } }
    return best;
}

// Sutherland-Hodgman: keep the part of `poly` on the inner side of the plane (n . x <= d).
inline std::vector<V3> ClipAgainstPlane(const std::vector<V3>& poly, V3 n, float d) {
    std::vector<V3> out; if (poly.empty()) return out;
    for (size_t i = 0; i < poly.size(); ++i) {
        const V3 a = poly[i], b = poly[(i + 1) % poly.size()];
        const float da = Dot(n, a) - d, db = Dot(n, b) - d; const bool ina = da <= 0, inb = db <= 0;
        if (ina) out.push_back(a);
        if (ina != inb) { const float t = da / (da - db); out.push_back(a + (b - a) * t); }
    }
    return out;
}

// Reduce to at most four points that span the largest patch: the deepest first, then the farthest from it, then the two that make the
// largest triangle area on either side. Keeps the support polygon wide so a resting body does not rock.
inline std::vector<Point> Reduce(std::vector<Point> pts) {
    if (pts.size() <= 4) return pts;
    std::vector<Point> out; size_t deepest = 0; for (size_t i = 1; i < pts.size(); ++i) if (pts[i].depth > pts[deepest].depth) deepest = i;
    out.push_back(pts[deepest]);
    size_t far = 0; float fd = -1; for (size_t i = 0; i < pts.size(); ++i) { const float d = Len2(pts[i].position - out[0].position); if (d > fd) { fd = d; far = i; } } out.push_back(pts[far]);
    auto triArea = [&](V3 a, V3 b, V3 c) { return Len(Cross(b - a, c - a)); };
    size_t p3 = 0; float best = -1; for (size_t i = 0; i < pts.size(); ++i) { const float a = triArea(out[0].position, out[1].position, pts[i].position); if (a > best) { best = a; p3 = i; } } out.push_back(pts[p3]);
    size_t p4 = 0; float best2 = -1; for (size_t i = 0; i < pts.size(); ++i) {                    // largest area on the OTHER side of the first triangle
        const V3 n = Cross(out[1].position - out[0].position, out[2].position - out[0].position); const float side = Dot(n, pts[i].position - out[0].position);
        const float a = triArea(out[0].position, out[2].position, pts[i].position) + triArea(out[1].position, out[2].position, pts[i].position);
        if (side < 0 || out.size() == 3) { if (a > best2) { best2 = a; p4 = i; } } }
    if (best2 > 0) out.push_back(pts[p4]);
    return out;
}

// Closest points between two segments (for edge-edge contacts).
inline void ClosestOnSegments(V3 p1, V3 q1, V3 p2, V3 q2, V3& c1, V3& c2) {
    const V3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2; const float a = Dot(d1, d1), e = Dot(d2, d2), f = Dot(d2, r); float s, t;
    if (a <= 1e-12f && e <= 1e-12f) { c1 = p1; c2 = p2; return; }
    if (a <= 1e-12f) { s = 0; t = std::fmin(1.0f, std::fmax(0.0f, f / e)); }
    else { const float c = Dot(d1, r);
        if (e <= 1e-12f) { t = 0; s = std::fmin(1.0f, std::fmax(0.0f, -c / a)); }
        else { const float b = Dot(d1, d2), den = a * e - b * b; s = den > 1e-12f ? std::fmin(1.0f, std::fmax(0.0f, (b * f - c * e) / den)) : 0.0f; t = (b * s + f) / e;
            if (t < 0) { t = 0; s = std::fmin(1.0f, std::fmax(0.0f, -c / a)); } else if (t > 1) { t = 1; s = std::fmin(1.0f, std::fmax(0.0f, (b - c) / a)); } } }
    c1 = p1 + d1 * s; c2 = p2 + d2 * t;
}

// Build the manifold. `axis` points from A to B and is the SAT axis of least overlap; `edgeContact` says it came from an edge-edge
// cross product. `penetration` is the SAT overlap. Returns false if no contact point could be formed.
inline bool Build(const Poly& A, const Poly& B, V3 axis, bool edgeContact, float penetration, Result& out) {
    out.points.clear(); out.normal = axis; out.edgeEdge = false;
    if (A.vertices.empty() || B.vertices.empty() || !Finite(axis) || Len2(axis) < 1e-12f) return false;
    axis = Normalized(axis);

    // Edge-edge: pick, on each body, the edge most aligned with being the supporting edge along the axis, and take the closest points.
    auto supportingEdge = [&](const Poly& p, V3 dir, V3& e0, V3& e1) -> bool {
        // the vertex furthest along dir, then its incident edge most perpendicular to dir (the edge lying along the contact)
        int vi = 0; float bd = -1e30f; for (size_t i = 0; i < p.vertices.size(); ++i) { const float d = Dot(p.vertices[i], dir); if (d > bd) { bd = d; vi = (int)i; } }
        float bestPerp = 2.0f; int bj = -1;
        for (const auto& f : p.faces) for (size_t k = 0; k < f.size(); ++k) { const int a = f[k], b = f[(k + 1) % f.size()]; if (a != vi && b != vi) continue; const int other = (a == vi) ? b : a;
            const V3 e = Normalized(p.vertices[other] - p.vertices[vi]); const float perp = std::fabs(Dot(e, dir)); if (perp < bestPerp) { bestPerp = perp; bj = other; } }
        if (bj < 0) return false; e0 = p.vertices[vi]; e1 = p.vertices[bj]; return true; };
    if (edgeContact) {
        V3 a0, a1, b0, b1; if (supportingEdge(A, axis, a0, a1) && supportingEdge(B, -axis, b0, b1)) {
            V3 ca, cb; ClosestOnSegments(a0, a1, b0, b1, ca, cb); out.edgeEdge = true; out.points.push_back({ (ca + cb) * 0.5f, penetration }); return true; } }

    // Face contact. Reference = the body with the face MOST aligned with the axis (A looking along +axis, B along -axis).
    const int fa = MostAlignedFace(A, axis), fb = MostAlignedFace(B, -axis); if (fa < 0 || fb < 0) return false;
    const float alignA = Dot(FaceNormal(A, A.faces[fa]), axis), alignB = Dot(FaceNormal(B, B.faces[fb]), -axis);
    const bool refIsA = alignA >= alignB;
    const Poly& ref = refIsA ? A : B; const Poly& inc = refIsA ? B : A; const int rf = refIsA ? fa : fb;
    const V3 refN = refIsA ? FaceNormal(A, A.faces[fa]) : FaceNormal(B, B.faces[fb]);        // outward from the reference body
    // incident face on the other body: the one most anti-aligned with the reference normal
    int incF = 0; { float bd = 2.0f; for (size_t i = 0; i < inc.faces.size(); ++i) { const float d = Dot(FaceNormal(inc, inc.faces[i]), refN); if (d < bd) { bd = d; incF = (int)i; } } }
    std::vector<V3> poly; for (int i : inc.faces[incF]) poly.push_back(inc.vertices[i]);
    // clip against every side plane of the reference face: for each edge of the reference face, the plane through the edge containing refN
    const auto& rfIdx = ref.faces[rf];
    for (size_t k = 0; k < rfIdx.size() && !poly.empty(); ++k) {
        const V3 v0 = ref.vertices[rfIdx[k]], v1 = ref.vertices[rfIdx[(k + 1) % rfIdx.size()]];
        V3 side = Cross(v1 - v0, refN); side = Normalized(side);                 // points outward from the face's edge
        poly = ClipAgainstPlane(poly, side, Dot(side, v0));
    }
    if (poly.empty()) return false;
    const float refD = Dot(refN, ref.vertices[rfIdx[0]]);
    std::vector<Point> keep;
    for (const V3& p : poly) { const float depth = refD - Dot(refN, p) * 1.0f; /* distance below the reference plane, >0 = penetrating the reference body */
        // for the reference body, "below the plane" means inside it: depth = refD - n.p is positive when p is inside.
        if (depth >= -0.01f) keep.push_back({ p, std::fmax(0.0f, depth) }); }
    if (keep.empty()) return false;
    // the contact normal always points from A to B; the reference normal points out of the reference body
    out.normal = refIsA ? refN : -refN;
    // contact points sit midway between the two surfaces so both bodies see the same lever arm
    for (Point& k : keep) k.position = k.position + refN * (k.depth * 0.5f);
    out.points = Reduce(std::move(keep));
    return !out.points.empty();
}

} // namespace Manifold
#endif
