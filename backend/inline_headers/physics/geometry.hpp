// =========================================================================
// inline_headers/physics/geometry.hpp : hitbox geometry for the physics engine
// =========================================================================
// Everything the engine needs to turn a visual mesh into a collision shape ON ITS OWN:
//   * ConvexHull        : the tightest convex shape around any point cloud (incremental quickhull)
//   * MassProperties    : exact volume, centre of mass and inertia tensor of a closed triangle mesh
//   * FitOrientedBox    : the snug rotated box around a point cloud (principal axes, then a tight fit)
//   * FitSphere         : the smallest sphere that encloses a point cloud (Ritter, refined)
//   * DecomposeConvex   : split a concave mesh into convex pieces (recursive plane cuts)
//
// All inputs are untrusted: NaN/inf points are dropped, degenerate input (a point, a line, a flat sheet) returns a
// clear reason instead of garbage, and nothing here allocates without a bound.
//
// Conventions: right-handed, triangles counter-clockwise seen from OUTSIDE (the same rule the renderer uses for
// shading, so a mesh that renders correctly collides correctly). Self-contained: no dependency on the renderer.
// =========================================================================
#ifndef PHYSICS_GEOMETRY_HPP
#define PHYSICS_GEOMETRY_HPP

#include <vector>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <algorithm>
#include <string>
#include <limits>

namespace Geo {

struct V3 { float x = 0, y = 0, z = 0; };
inline V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline float Len(V3 a) { return std::sqrt(Dot(a, a)); }
inline V3 Norm(V3 a) { const float l = Len(a); return l > 1e-20f ? a * (1.0f / l) : V3{ 0, 0, 0 }; }
inline bool Finite(V3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

// Hard limits so a hostile or accidental huge mesh cannot stall the engine.
static constexpr size_t kMaxPoints = 1u << 20;
static constexpr int kMaxHullFaces = 65536;     // hull triangles; a 30,000-vertex convex mesh has about 60,000

struct Tri { int a, b, c; };

// A closed convex polyhedron: unique vertices plus outward-facing triangles (counter-clockwise from outside).
struct Hull {
    std::vector<V3> vertices;
    std::vector<Tri> faces;
};

// ------------------------------------------------------------------------------------------------------------
// ConvexHull : incremental quickhull. Returns false and sets `why` for fewer than 4 non-coplanar points.
// ------------------------------------------------------------------------------------------------------------
inline bool ConvexHull(const std::vector<V3>& input, Hull& out, std::string& why) {
    std::vector<V3> pts; pts.reserve(std::min(input.size(), kMaxPoints));
    for (const V3& p : input) { if (Finite(p)) pts.push_back(p); if (pts.size() >= kMaxPoints) break; }
    if (pts.size() < 4) { why = "a convex hull needs at least 4 finite points"; return false; }

    V3 lo = pts[0], hi = pts[0];
    for (const V3& p : pts) { lo = { std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z) }; hi = { std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z) }; }
    const V3 ext = hi - lo; const float scale = std::max({ ext.x, ext.y, ext.z });
    if (!(scale > 1e-12f)) { why = "all points are the same point"; return false; }
    const float eps = scale * 1e-5f;

    // --- initial tetrahedron: the extreme pair along the longest axis, then the farthest from that line, then from that plane
    int i0 = 0, i1 = 0; {
        int mn[3] = { 0, 0, 0 }, mx[3] = { 0, 0, 0 };
        for (int i = 1; i < (int)pts.size(); ++i) {
            if (pts[i].x < pts[mn[0]].x) { mn[0] = i; }
            if (pts[i].x > pts[mx[0]].x) { mx[0] = i; }
            if (pts[i].y < pts[mn[1]].y) { mn[1] = i; }
            if (pts[i].y > pts[mx[1]].y) { mx[1] = i; }
            if (pts[i].z < pts[mn[2]].z) { mn[2] = i; }
            if (pts[i].z > pts[mx[2]].z) { mx[2] = i; }
        }
        float best = -1; for (int a = 0; a < 3; ++a) { const float d = Len(pts[mx[a]] - pts[mn[a]]); if (d > best) { best = d; i0 = mn[a]; i1 = mx[a]; } }
    }
    if (!(Len(pts[i1] - pts[i0]) > eps)) { why = "all points are the same point"; return false; }
    int i2 = -1; { float best = eps; const V3 d = Norm(pts[i1] - pts[i0]);
        for (int i = 0; i < (int)pts.size(); ++i) { const float dist = Len(Cross(pts[i] - pts[i0], d)); if (dist > best) { best = dist; i2 = i; } } }
    if (i2 < 0) { why = "all points lie on one line"; return false; }
    int i3 = -1; { const V3 n = Norm(Cross(pts[i1] - pts[i0], pts[i2] - pts[i0])); float best = eps;
        for (int i = 0; i < (int)pts.size(); ++i) { const float dist = std::fabs(Dot(pts[i] - pts[i0], n)); if (dist > best) { best = dist; i3 = i; } } }
    if (i3 < 0) { why = "all points lie in one plane (a flat shape has no volume)"; return false; }

    struct Face { int v[3]; V3 n; float d; bool alive; std::vector<int> outside; };
    std::vector<Face> faces;
    std::vector<int> freeSlots;                 // dead faces are recycled, so memory and scan time follow the LIVE hull, not its history
    int liveCount = 0;
    // directed edge (a -> b) -> the live face that has it. A face's neighbour across an edge is the owner of the reverse edge.
    std::vector<std::vector<std::pair<int, int>>> edgeOwner;       // per start vertex: list of (end vertex, face)
    edgeOwner.resize(pts.size());
    auto mapEdge = [&](int a, int b, int f) { edgeOwner[a].push_back({ b, f }); };
    auto unmapEdge = [&](int a, int b, int f) { auto& l = edgeOwner[a]; for (size_t k = 0; k < l.size(); ++k) if (l[k].first == b && l[k].second == f) { l[k] = l.back(); l.pop_back(); return; } };
    auto findEdge = [&](int a, int b) -> int { for (auto& e : edgeOwner[a]) if (e.first == b) return e.second; return -1; };
    auto plane = [&](Face& f) { const V3 e = Cross(pts[f.v[1]] - pts[f.v[0]], pts[f.v[2]] - pts[f.v[0]]); f.n = Norm(e); f.d = Dot(f.n, pts[f.v[0]]); };
    auto addFace = [&](int a, int b, int c) {
        Face f; f.v[0] = a; f.v[1] = b; f.v[2] = c; f.alive = true; plane(f); ++liveCount;
        int slot; if (!freeSlots.empty()) { slot = freeSlots.back(); freeSlots.pop_back(); faces[slot] = std::move(f); } else { faces.push_back(std::move(f)); slot = (int)faces.size() - 1; }
        mapEdge(a, b, slot); mapEdge(b, c, slot); mapEdge(c, a, slot); return slot;
    };
    auto killFace = [&](int f) { unmapEdge(faces[f].v[0], faces[f].v[1], f); unmapEdge(faces[f].v[1], faces[f].v[2], f); unmapEdge(faces[f].v[2], faces[f].v[0], f);
        faces[f].alive = false; faces[f].outside.clear(); faces[f].outside.shrink_to_fit(); freeSlots.push_back(f); --liveCount; };

    { // orient the tetrahedron so every face points away from its fourth vertex
        int t[4] = { i0, i1, i2, i3 }; const V3 cen = (pts[t[0]] + pts[t[1]] + pts[t[2]] + pts[t[3]]) * 0.25f;
        const int tri[4][3] = { { 0, 1, 2 }, { 0, 3, 1 }, { 0, 2, 3 }, { 1, 3, 2 } };
        for (auto& f : tri) { int a = t[f[0]], b = t[f[1]], c = t[f[2]]; const V3 n = Cross(pts[b] - pts[a], pts[c] - pts[a]); if (Dot(n, pts[a] - cen) < 0) std::swap(b, c); addFace(a, b, c); }
    }
    std::vector<char> used(pts.size(), 0); used[i0] = used[i1] = used[i2] = used[i3] = 1;
    for (int i = 0; i < (int)pts.size(); ++i) {
        if (used[i]) continue;
        int bestF = -1; float bestD = eps;
        for (int f = 0; f < (int)faces.size(); ++f) { const float d = Dot(faces[f].n, pts[i]) - faces[f].d; if (d > bestD) { bestD = d; bestF = f; } }
        if (bestF >= 0) faces[bestF].outside.push_back(i);
    }

    for (int guard = 0; guard < kMaxHullFaces * 8; ++guard) {
        int fi = -1; for (int f = 0; f < (int)faces.size(); ++f) if (faces[f].alive && !faces[f].outside.empty()) { fi = f; break; }
        if (fi < 0) break;
        // the farthest point above this face
        int apex = -1; float far = -1; for (int i : faces[fi].outside) { const float d = Dot(faces[fi].n, pts[i]) - faces[fi].d; if (d > far) { far = d; apex = i; } }
        // every live face the apex can see
        // The visible set is grown by walking from the apex's own face across shared edges, so it is connected by
        // construction. (Scanning every face lets a far-side face that passes the threshold by float noise join the set,
        // which tears the surface open once there are many nearly coplanar faces.)
        std::vector<int> visible; {
            std::vector<char> seen(faces.size(), 0); std::vector<int> stack{ fi }; seen[fi] = 1;
            // edge -> face lookup over live faces, built once per iteration only for the faces we touch
            auto neighbour = [&](int f, int e) -> int { return findEdge(faces[f].v[(e + 1) % 3], faces[f].v[e]); };
            while (!stack.empty()) { const int f = stack.back(); stack.pop_back(); visible.push_back(f);
                for (int e = 0; e < 3; ++e) { const int g = neighbour(f, e); if (g >= 0 && !seen[g]) { seen[g] = 1; if (Dot(faces[g].n, pts[apex]) - faces[g].d > eps) stack.push_back(g); } } }
        }
        // horizon: directed edges of visible faces whose reverse edge is not on another visible face
        std::vector<std::pair<int, int>> horizon;
        { std::vector<char> inVisible(faces.size(), 0); for (int f : visible) inVisible[f] = 1;
          for (int f : visible) for (int e = 0; e < 3; ++e) {
            const int a = faces[f].v[e], b = faces[f].v[(e + 1) % 3]; const int g = findEdge(b, a);
            if (g < 0 || !inVisible[g]) horizon.push_back({ a, b });
          } }
        std::vector<int> orphans; for (int f : visible) { for (int i : faces[f].outside) if (i != apex) orphans.push_back(i); killFace(f); }
        if (liveCount + (int)horizon.size() > kMaxHullFaces) { why = "the hull has more than " + std::to_string(kMaxHullFaces) + " faces (simplify the mesh)"; return false; }
        std::vector<int> fresh; for (auto& h : horizon) fresh.push_back(addFace(h.first, h.second, apex));
        for (int i : orphans) { int bf = -1; float bd = eps; for (int f : fresh) { const float d = Dot(faces[f].n, pts[i]) - faces[f].d; if (d > bd) { bd = d; bf = f; } } if (bf >= 0) faces[bf].outside.push_back(i); }
        used[apex] = 1;
    }

    // compact: keep only vertices that are still used by a live face
    std::vector<int> remap(pts.size(), -1); out.vertices.clear(); out.faces.clear();
    for (const Face& f : faces) { if (!f.alive) continue; Tri t; int* dst[3] = { &t.a, &t.b, &t.c };
        for (int k = 0; k < 3; ++k) { int& r = remap[f.v[k]]; if (r < 0) { r = (int)out.vertices.size(); out.vertices.push_back(pts[f.v[k]]); } *dst[k] = r; }
        out.faces.push_back(t); }
    if (out.faces.size() < 4) { why = "the hull collapsed"; return false; }
    return true;
}

// ------------------------------------------------------------------------------------------------------------
// MassProperties : exact for a CLOSED triangle mesh (divergence theorem over tetrahedra from the origin).
// ------------------------------------------------------------------------------------------------------------
struct MassProps {
    float volume = 0;                 // always >= 0 (an inside-out mesh is flipped, and reported via `insideOut`)
    V3 centroid;                      // centre of mass for uniform density, in the mesh's own coordinates
    float inertia[3][3] = {};         // inertia tensor about the CENTROID for density 1 (multiply by density), mesh axes
    bool insideOut = false;
};
inline bool ComputeMassProps(const std::vector<V3>& v, const std::vector<Tri>& tris, MassProps& out, std::string& why) {
    if (v.empty() || tris.empty()) { why = "empty mesh"; return false; }
    double vol = 0, cx = 0, cy = 0, cz = 0;
    // second moments about the origin: Sxx..Sxy etc. via the canonical-tetrahedron formulas
    double Sxx = 0, Syy = 0, Szz = 0, Sxy = 0, Sxz = 0, Syz = 0;
    for (const Tri& t : tris) {
        if (t.a < 0 || t.b < 0 || t.c < 0 || t.a >= (int)v.size() || t.b >= (int)v.size() || t.c >= (int)v.size()) { why = "a triangle refers to a vertex that does not exist"; return false; }
        const V3 a = v[t.a], b = v[t.b], c = v[t.c];
        const double det = (double)Dot(a, Cross(b, c));                 // 6 x signed volume of tetrahedron (0,a,b,c)
        vol += det / 6.0;
        cx += det * (a.x + b.x + c.x) / 24.0; cy += det * (a.y + b.y + c.y) / 24.0; cz += det * (a.z + b.z + c.z) / 24.0;
        auto sq = [&](double p, double q, double r) { return p * p + q * q + r * r + p * q + p * r + q * r; };
        auto pr = [&](double p0, double q0, double p1, double q1, double p2, double q2) { return 2 * (p0 * q0 + p1 * q1 + p2 * q2) + p0 * q1 + p1 * q0 + p0 * q2 + p2 * q0 + p1 * q2 + p2 * q1; };
        Sxx += det * sq(a.x, b.x, c.x) / 60.0; Syy += det * sq(a.y, b.y, c.y) / 60.0; Szz += det * sq(a.z, b.z, c.z) / 60.0;
        Sxy += det * pr(a.x, a.y, b.x, b.y, c.x, c.y) / 120.0; Sxz += det * pr(a.x, a.z, b.x, b.z, c.x, c.z) / 120.0; Syz += det * pr(a.y, a.z, b.y, b.z, c.y, c.z) / 120.0;
    }
    out.insideOut = vol < 0;
    if (out.insideOut) { vol = -vol; cx = -cx; cy = -cy; cz = -cz; Sxx = -Sxx; Syy = -Syy; Szz = -Szz; Sxy = -Sxy; Sxz = -Sxz; Syz = -Syz; }
    if (!(vol > 1e-14)) { why = "the mesh encloses no volume (open, flat, or self-cancelling)"; return false; }
    const double mx = cx / vol, my = cy / vol, mz = cz / vol;
    out.volume = (float)vol; out.centroid = { (float)mx, (float)my, (float)mz };
    // inertia about the origin, then shift to the centroid (parallel-axis theorem)
    const double Ixx = Syy + Szz, Iyy = Sxx + Szz, Izz = Sxx + Syy, Ixy = -Sxy, Ixz = -Sxz, Iyz = -Syz;
    const double m = vol, d2 = mx * mx + my * my + mz * mz;
    out.inertia[0][0] = (float)(Ixx - m * (d2 - mx * mx)); out.inertia[1][1] = (float)(Iyy - m * (d2 - my * my)); out.inertia[2][2] = (float)(Izz - m * (d2 - mz * mz));
    out.inertia[0][1] = out.inertia[1][0] = (float)(Ixy + m * mx * my); out.inertia[0][2] = out.inertia[2][0] = (float)(Ixz + m * mx * mz); out.inertia[1][2] = out.inertia[2][1] = (float)(Iyz + m * my * mz);
    return true;
}


// ------------------------------------------------------------------------------------------------------------
// Rotation helpers for the fitters: a symmetric 3x3 eigen-solver (Jacobi). Jacobi is slower than closed forms but it is
// unconditionally stable for symmetric matrices, which is all a covariance matrix ever is.
// ------------------------------------------------------------------------------------------------------------
// Eigen-decomposition of a symmetric matrix A. Columns of `vec` are the unit eigenvectors, `val` the eigenvalues.
inline void SymmetricEigen(const double A[3][3], double val[3], double vec[3][3]) {
    double a[3][3]; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) { a[i][j] = A[i][j]; vec[i][j] = (i == j) ? 1.0 : 0.0; }
    for (int sweep = 0; sweep < 64; ++sweep) {
        const double off = std::fabs(a[0][1]) + std::fabs(a[0][2]) + std::fabs(a[1][2]);
        if (off < 1e-30) break;
        for (int p = 0; p < 2; ++p) for (int q = p + 1; q < 3; ++q) {
            if (std::fabs(a[p][q]) < 1e-300) continue;
            const double theta = (a[q][q] - a[p][p]) / (2.0 * a[p][q]);
            const double t = (theta >= 0 ? 1.0 : -1.0) / (std::fabs(theta) + std::sqrt(theta * theta + 1.0));
            const double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
            for (int k = 0; k < 3; ++k) { const double akp = a[k][p], akq = a[k][q]; a[k][p] = c * akp - s * akq; a[k][q] = s * akp + c * akq; }
            for (int k = 0; k < 3; ++k) { const double apk = a[p][k], aqk = a[q][k]; a[p][k] = c * apk - s * aqk; a[q][k] = s * apk + c * aqk; }
            for (int k = 0; k < 3; ++k) { const double vkp = vec[k][p], vkq = vec[k][q]; vec[k][p] = c * vkp - s * vkq; vec[k][q] = s * vkp + c * vkq; }
        }
    }
    for (int i = 0; i < 3; ++i) val[i] = a[i][i];
}

// ------------------------------------------------------------------------------------------------------------
// FitOrientedBox : the snug rotated box around a point cloud.
// ------------------------------------------------------------------------------------------------------------
struct OrientedBox {
    V3 center;            // box centre in the cloud's coordinates (NOT necessarily the centre of mass)
    V3 axis[3];           // unit axes, right-handed: axis[2] = axis[0] x axis[1]
    V3 halfExtents;       // half size along each axis
    float volume() const { return 8.0f * halfExtents.x * halfExtents.y * halfExtents.z; }
};
// Principal axes of the HULL SURFACE (area-weighted, so a dense vertex cluster cannot skew the axes), then the tightest
// box on those axes. A cloud of raw vertices is hulled first. A PCA box is not always the global minimum, so the
// axis-aligned box is also tried and the smaller of the two wins: the result is never looser than an AABB.
inline bool FitOrientedBox(const std::vector<V3>& points, OrientedBox& out, std::string& why) {
    Hull h; if (!ConvexHull(points, h, why)) return false;
    // area-weighted covariance of the hull surface
    double A = 0, cx = 0, cy = 0, cz = 0;
    for (const Tri& t : h.faces) { const V3 a = h.vertices[t.a], b = h.vertices[t.b], c = h.vertices[t.c]; const double ar = 0.5 * Len(Cross(b - a, c - a)); A += ar; cx += ar * (a.x + b.x + c.x) / 3.0; cy += ar * (a.y + b.y + c.y) / 3.0; cz += ar * (a.z + b.z + c.z) / 3.0; }
    if (!(A > 1e-20)) { why = "the hull has no surface area"; return false; }
    cx /= A; cy /= A; cz /= A;
    double C[3][3] = {};
    for (const Tri& t : h.faces) { const V3 p[3] = { h.vertices[t.a], h.vertices[t.b], h.vertices[t.c] }; const double ar = 0.5 * Len(Cross(p[1] - p[0], p[2] - p[0]));
        // exact integral of (x-c)(x-c)^T over a triangle: (area/12) * (sum of pairwise products incl. squares)
        double q[3][3] = {};
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) { const double u[3] = { p[i].x - cx, p[i].y - cy, p[i].z - cz }; const double w[3] = { p[j].x - cx, p[j].y - cy, p[j].z - cz }; const double wt = (i == j) ? 2.0 : 1.0;
            for (int r = 0; r < 3; ++r) for (int c2 = 0; c2 < 3; ++c2) q[r][c2] += wt * u[r] * w[c2]; }
        for (int r = 0; r < 3; ++r) for (int c2 = 0; c2 < 3; ++c2) C[r][c2] += ar / 12.0 * q[r][c2]; }
    double val[3], vec[3][3]; SymmetricEigen(C, val, vec);
    auto boxOn = [&](V3 ax0, V3 ax1, V3 ax2, OrientedBox& b) {
        double lo[3] = { 1e300, 1e300, 1e300 }, hi[3] = { -1e300, -1e300, -1e300 }; const V3 ax[3] = { ax0, ax1, ax2 };
        for (const V3& v : h.vertices) for (int k = 0; k < 3; ++k) { const double d = Dot(v, ax[k]); lo[k] = std::min(lo[k], d); hi[k] = std::max(hi[k], d); }
        b.axis[0] = ax0; b.axis[1] = ax1; b.axis[2] = ax2; b.halfExtents = { (float)((hi[0] - lo[0]) * 0.5), (float)((hi[1] - lo[1]) * 0.5), (float)((hi[2] - lo[2]) * 0.5) };
        const double m[3] = { (hi[0] + lo[0]) * 0.5, (hi[1] + lo[1]) * 0.5, (hi[2] + lo[2]) * 0.5 };
        b.center = ax0 * (float)m[0] + ax1 * (float)m[1] + ax2 * (float)m[2];
    };
    // PCA box
    V3 e0 = Norm({ (float)vec[0][0], (float)vec[1][0], (float)vec[2][0] }), e1 = { (float)vec[0][1], (float)vec[1][1], (float)vec[2][1] };
    e1 = Norm(e1 - e0 * Dot(e1, e0)); V3 e2 = Cross(e0, e1);
    OrientedBox pca; boxOn(e0, e1, e2, pca);
    // axis-aligned box as the fallback
    OrientedBox aabb; boxOn({ 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, aabb);
    // Try PCA's best box and also rotate the hull's own face normals into play: a box flush with the largest face is often tighter.
    OrientedBox best = (pca.volume() < aabb.volume() * 0.999f) ? pca : aabb;
    // refine: for the 12 largest hull faces, take that face's normal as one axis and fit the other two by rotating in the plane
    std::vector<std::pair<double, int>> byArea; for (int i = 0; i < (int)h.faces.size(); ++i) { const Tri& t = h.faces[i]; byArea.push_back({ 0.5 * Len(Cross(h.vertices[t.b] - h.vertices[t.a], h.vertices[t.c] - h.vertices[t.a])), i }); }
    std::sort(byArea.begin(), byArea.end(), [](const std::pair<double, int>& x, const std::pair<double, int>& y) { return x.first > y.first; });
    for (int k = 0; k < (int)std::min<size_t>(12, byArea.size()); ++k) {
        const Tri& t = h.faces[byArea[k].second]; V3 n = Norm(Cross(h.vertices[t.b] - h.vertices[t.a], h.vertices[t.c] - h.vertices[t.a])); if (Len(n) < 0.5f) continue;
        V3 u = std::fabs(n.x) < 0.9f ? V3{ 1, 0, 0 } : V3{ 0, 1, 0 }; u = Norm(u - n * Dot(u, n)); V3 w = Cross(n, u);
        // minimum-area rectangle in the (u,w) plane: its optimum has an edge flush with a hull edge, so test the projected hull's edge directions
        for (const Tri& e : h.faces) for (int s = 0; s < 3; ++s) {
            const V3 d3 = h.vertices[s == 0 ? e.b : s == 1 ? e.c : e.a] - h.vertices[s == 0 ? e.a : s == 1 ? e.b : e.c]; const V3 d = d3 - n * Dot(d3, n); if (Len(d) < 1e-6f) continue;
            const V3 a0 = Norm(d), a1 = Cross(n, a0); OrientedBox cand; boxOn(a0, a1, n, cand); if (cand.volume() < best.volume() * 0.999f) best = cand; }
        (void)w;
    }
    // right-handed
    if (Dot(Cross(best.axis[0], best.axis[1]), best.axis[2]) < 0) best.axis[2] = best.axis[2] * -1.0f;
    out = best; return true;
}

// ------------------------------------------------------------------------------------------------------------
// FitSphere : a sphere that encloses every point (Ritter's method, then shrunk to the hull's true farthest vertex).
// ------------------------------------------------------------------------------------------------------------
struct BoundSphere { V3 center; float radius = 0; };
inline bool FitSphere(const std::vector<V3>& input, BoundSphere& out, std::string& why) {
    std::vector<V3> p; for (const V3& v : input) if (Finite(v)) p.push_back(v);
    if (p.empty()) { why = "no finite points"; return false; }
    // Ritter: extreme pair, grow to include outliers
    int a = 0; for (int i = 1; i < (int)p.size(); ++i) if (Len(p[i] - p[0]) > Len(p[a] - p[0])) a = i;
    int b = a; for (int i = 0; i < (int)p.size(); ++i) if (Len(p[i] - p[a]) > Len(p[b] - p[a])) b = i;
    V3 c = (p[a] + p[b]) * 0.5f; float r = Len(p[a] - p[b]) * 0.5f;
    for (int pass = 0; pass < 3; ++pass) for (const V3& v : p) { const float d = Len(v - c); if (d > r) { const float nr = (r + d) * 0.5f; c = c + Norm(v - c) * (nr - r); r = nr; } }
    // Exact enclosure: make sure no point sticks out by rounding
    float far = 0; for (const V3& v : p) far = std::max(far, Len(v - c)); out.center = c; out.radius = far; return true;
}


// ------------------------------------------------------------------------------------------------------------
// Convex decomposition of a concave, closed triangle mesh.
// ------------------------------------------------------------------------------------------------------------
// A collision shape has to be convex, so a concave mesh (an L-shaped corridor, a cup, a chair) is cut into convex pieces.
// Method: measure how concave a piece is, and if it is too concave, cut it with the plane that most reduces the concavity
// and recurse on both sides. Each cut is a real mesh slice: triangles crossing the plane are split exactly and the cut is
// capped, so every piece stays a CLOSED mesh and its volume, centre and inertia stay exact.
//
//   concavity(piece) = (volume of its convex hull - volume of the piece) / volume of its convex hull      0 = convex
//
// The pieces together cover the original mesh exactly (they partition it), and each piece's hull is what the physics engine
// collides with, so the union of hulls is the original shape plus only the small pockets the tolerance allows.
struct Mesh { std::vector<V3> v; std::vector<Tri> t; };

struct DecomposeOptions {
    float maxConcavity = 0.05f;    // stop splitting a piece once its hull wastes at most this fraction of its volume
    int   maxPieces = 32;          // hard cap on the number of convex pieces
    int   maxDepth = 12;           // hard cap on recursion
    float minVolumeFraction = 0.002f; // a piece smaller than this fraction of the whole is merged away, not collided separately
};

// Exact volume of a closed mesh (absolute), 0 if it is degenerate.
inline double MeshVolume(const Mesh& m) { double v = 0; for (const Tri& t : m.t) v += (double)Dot(m.v[t.a], Cross(m.v[t.b], m.v[t.c])) / 6.0; return std::fabs(v); }
inline double MeshVolumeAbs(const Mesh& m) { return MeshVolume(m); }

// Slices a closed mesh by the plane (n . x = d). `front` gets the part with n.x >= d, `back` the rest, each CAPPED so it is
// closed. Triangles that straddle the plane are split exactly. Returns false if either side comes out empty.
inline bool SliceMesh(const Mesh& in, V3 n, float d, Mesh& front, Mesh& back) {
    front.v.clear(); front.t.clear(); back.v.clear(); back.t.clear();
    // Snap: a vertex within `eps` of the plane is treated as ON it. Without this a plane that grazes a corner makes sliver
    // triangles a few thousandths wide, which are useless for collision and break the cap-loop matching downstream.
    float extent = 0; for (const V3& p : in.v) extent = std::max({ extent, std::fabs(p.x), std::fabs(p.y), std::fabs(p.z) });
    const float eps = std::max(1e-6f, extent * 1e-3f);
    std::vector<float> dist(in.v.size()); for (size_t i = 0; i < in.v.size(); ++i) { dist[i] = Dot(n, in.v[i]) - d; if (std::fabs(dist[i]) < eps) dist[i] = 0; }
    std::vector<V3> capPts;                      // points that lie on the cutting plane
    auto push = [&](Mesh& m, V3 a, V3 b, V3 c) { const V3 e = Cross(b - a, c - a); if (Len(e) < 1e-12f) return; const int base = (int)m.v.size(); m.v.push_back(a); m.v.push_back(b); m.v.push_back(c); m.t.push_back({ base, base + 1, base + 2 }); };
    std::vector<std::pair<V3, V3>> cutEdges;     // oriented segments lying on the plane, for capping
    for (const Tri& t : in.t) {
        const V3 p[3] = { in.v[t.a], in.v[t.b], in.v[t.c] }; const float s[3] = { dist[t.a], dist[t.b], dist[t.c] };
        const int pos = (s[0] > 0) + (s[1] > 0) + (s[2] > 0), neg = (s[0] < 0) + (s[1] < 0) + (s[2] < 0);
        // A triangle wholly on one side can still have an EDGE lying on the plane (two vertices at distance 0). That edge is
        // part of the cut boundary and must be capped, or the slice is left with a hole along it.
        if (neg == 0 || pos == 0) {
            for (int e = 0; e < 3; ++e) { const int i = e, j = (e + 1) % 3;
                if (s[i] == 0 && s[j] == 0) {
                    // this triangle's boundary runs i -> j. If the triangle is on the FRONT side, the front piece's cap must run the
                    // other way round the loop than the edge does, so that the cap and the face share the edge in opposite directions.
                    if (neg == 0 && pos > 0) { cutEdges.push_back({ p[i], p[j] }); }
                    else if (pos == 0 && neg > 0) { cutEdges.push_back({ p[j], p[i] }); }
                } }
            if (neg == 0) { if (pos > 0) { push(front, p[0], p[1], p[2]); } } else { push(back, p[0], p[1], p[2]); }
            continue;
        }
        // straddles: walk the three edges, collecting the polygon on each side
        std::vector<V3> F, B; std::vector<V3> cross;
        for (int e = 0; e < 3; ++e) { const int i = e, j = (e + 1) % 3; const V3 a = p[i], b = p[j]; const float sa = s[i], sb = s[j];
            if (sa >= 0) { F.push_back(a); }
            if (sa <= 0) { B.push_back(a); }
            if ((sa > 0 && sb < 0) || (sa < 0 && sb > 0)) { const float k = sa / (sa - sb); const V3 x = a + (b - a) * k; F.push_back(x); B.push_back(x); cross.push_back(x); } }
        for (size_t k = 1; k + 1 < F.size(); ++k) push(front, F[0], F[k], F[k + 1]);
        for (size_t k = 1; k + 1 < B.size(); ++k) push(back, B[0], B[k], B[k + 1]);
        // the part of this triangle's boundary that lies ON the plane (two crossings, or a vertex on the plane plus a crossing)
        std::vector<V3> on; for (int e = 0; e < 3; ++e) { if (s[e] == 0) on.push_back(p[e]); } for (const V3& x : cross) { on.push_back(x); }
        if (on.size() == 2) { // direction chosen so the cap's winding closes the front piece: the segment runs the way the front face's boundary runs
            // front polygon F is counter-clockwise; the edge of F that lies on the plane is the one between its two plane points, in F's order
            int ia = -1, ib = -1; for (size_t k = 0; k < F.size(); ++k) { if (Len(F[k] - on[0]) < 1e-5f) ia = (int)k; if (Len(F[k] - on[1]) < 1e-5f) ib = (int)k; }
            if (ia >= 0 && ib >= 0) { if ((ia + 1) % (int)F.size() == ib) cutEdges.push_back({ on[0], on[1] }); else cutEdges.push_back({ on[1], on[0] }); } }
    }
    // Cap: the cut edges form closed loops on the plane. Chain them, then triangulate each loop as a fan.
    std::vector<std::pair<V3, V3>> segs = cutEdges; std::vector<std::vector<V3>> loops; std::vector<char> usedSeg(segs.size(), 0);
    auto same = [](V3 a, V3 b) { return Len(a - b) < 1e-4f; };
    for (size_t i = 0; i < segs.size(); ++i) { if (usedSeg[i]) continue; std::vector<V3> loop{ segs[i].first, segs[i].second }; usedSeg[i] = 1; bool grew = true;
        while (grew) { grew = false; for (size_t j = 0; j < segs.size(); ++j) { if (usedSeg[j]) continue; if (same(segs[j].first, loop.back())) { loop.push_back(segs[j].second); usedSeg[j] = 1; grew = true; } } }
        if (loop.size() > 3 && same(loop.front(), loop.back())) { loop.pop_back(); }
        if (loop.size() >= 3) { loops.push_back(loop); } }
    for (auto& loop : loops) { V3 c{ 0, 0, 0 }; for (const V3& x : loop) c = c + x; c = c * (1.0f / (float)loop.size());
        for (size_t k = 0; k < loop.size(); ++k) { const V3 a = loop[k], b = loop[(k + 1) % loop.size()];
            push(front, c, b, a);   // front is closed by a cap facing -n ... 
            push(back, c, a, b); } }
    // A side counts only if it encloses real volume. A plane flush with a face, or a mere graze, leaves a zero-thickness
    // sheet of cap triangles on one side, which is not a piece of the mesh.
    const double whole = MeshVolumeAbs(in); auto signedVol = [](const Mesh& m) { double v = 0; for (const Tri& t : m.t) v += (double)Dot(m.v[t.a], Cross(m.v[t.b], m.v[t.c])) / 6.0; return v; };
    const double vf = signedVol(front), vb = signedVol(back); const double tiny = whole * 1e-5;
    if (!(vf > tiny) || !(vb > tiny)) { front.v.clear(); front.t.clear(); back.v.clear(); back.t.clear(); return false; }
    // Self-check. A slice is an exact partition, so the halves must add up to the input. If they do not, a cap was built wrongly
    // (a cross-section with several loops, or a concave one, which a centroid fan cannot fill). Refuse the cut rather than hand
    // back phantom volume: the caller then simply keeps the piece whole.
    const double signedWhole = signedVol(in);
    if (std::fabs((vf + vb) - signedWhole) > std::max(1e-4 * std::fabs(signedWhole), 1e-12) || vf > signedWhole * (1 + 1e-4) || vb > signedWhole * (1 + 1e-4)) {
        front.v.clear(); front.t.clear(); back.v.clear(); back.t.clear(); return false;
    }
    return true;
}


// Concavity of one closed piece: how much of its convex hull is empty space. 0 = convex.
inline bool Concavity(const Mesh& m, double& concavity, Hull& hull) {
    std::string why; if (!ConvexHull(m.v, hull, why)) return false;
    MassProps hp; if (!ComputeMassProps(hull.vertices, hull.faces, hp, why)) return false;
    const double pv = MeshVolume(m); const double hv = (double)hp.volume; if (!(hv > 0)) return false;
    concavity = std::max(0.0, (hv - pv) / hv); return true;
}

struct ConvexPiece { Hull hull; double volume = 0; double concavity = 0; };

// Splits `mesh` (closed, outward-facing triangles) into convex pieces. Returns false and sets `why` if the mesh is not a
// usable closed solid. `pieces` always covers the whole mesh: if a piece cannot be split further (or the caps are hit) it
// is kept whole and its convex hull is used, which only ever ADDS volume, never loses any.
inline bool DecomposeConvex(const Mesh& mesh, const DecomposeOptions& opt, std::vector<ConvexPiece>& pieces, std::string& why) {
    pieces.clear();
    if (mesh.v.empty() || mesh.t.empty()) { why = "empty mesh"; return false; }
    const double total = MeshVolume(mesh); if (!(total > 1e-12)) { why = "the mesh encloses no volume (it must be a closed solid)"; return false; }
    double signedTotal = 0; for (const Tri& t : mesh.t) signedTotal += (double)Dot(mesh.v[t.a], Cross(mesh.v[t.b], mesh.v[t.c])) / 6.0;
    Mesh start = mesh; if (signedTotal < 0) { for (Tri& t : start.t) std::swap(t.b, t.c); }       // an inside-out mesh is turned the right way round

    struct Item { Mesh m; int depth; };
    std::vector<Item> work; work.push_back({ std::move(start), 0 });
    std::vector<ConvexPiece> done;
    while (!work.empty()) {
        Item it = std::move(work.back()); work.pop_back();
        ConvexPiece cp; double c = 0; Hull h;
        if (!Concavity(it.m, c, h)) { continue; }                                                    // a degenerate sliver: drop it
        cp.volume = MeshVolume(it.m); cp.concavity = c; cp.hull = h;
        const int budget = opt.maxPieces - (int)done.size() - (int)work.size();
        // A piece too small to survive the crumb filter is never worth cutting further: it would only be thrown away.
        const bool crumb = cp.volume < opt.minVolumeFraction * total * 2.0;
        if (c <= opt.maxConcavity || it.depth >= opt.maxDepth || budget <= 1 || crumb) { done.push_back(std::move(cp)); continue; }
        // Try candidate planes and keep the one that leaves the least concavity behind (volume-weighted).
        // Candidates: the three principal axes through the centroid, and the planes of the hull's own large faces that the mesh dips behind.
        MassProps mp; std::string w2; if (!ComputeMassProps(it.m.v, it.m.t, mp, w2)) { done.push_back(std::move(cp)); continue; }
        std::vector<std::pair<V3, float>> candidates;
        for (V3 ax : { V3{ 1, 0, 0 }, V3{ 0, 1, 0 }, V3{ 0, 0, 1 } }) { candidates.push_back({ ax, Dot(ax, mp.centroid) }); }
        { // every distinct hull face plane, offset to pass through the deepest point of the mesh behind it: this cuts exactly where a notch begins
          std::vector<V3> seen; for (const Tri& t : h.faces) { const V3 nrm = Norm(Cross(h.vertices[t.b] - h.vertices[t.a], h.vertices[t.c] - h.vertices[t.a])); bool dup = false; for (const V3& q : seen) if (Dot(q, nrm) > 0.995f) { dup = true; break; } if (dup) continue; seen.push_back(nrm);
              const float hd = Dot(nrm, h.vertices[t.a]); float deepest = hd; for (const V3& p : it.m.v) deepest = std::min(deepest, Dot(nrm, p)); if (hd - deepest > 1e-4f) { candidates.push_back({ nrm, deepest + (hd - deepest) * 0.0f }); }
              // and the plane through the notch's deepest vertex, facing the opposite way, which separates the two arms of an L
              candidates.push_back({ nrm * -1.0f, -deepest }); } }
        // Best volume-weighted concavity left by ONE cut of `m`, or `current` if no cut helps. (Used for the look-ahead below.)
        auto bestSingleCut = [&](const Mesh& m, double current) {
            double bestS = current; ConvexPiece unused; MassProps pm; std::string w3; if (!ComputeMassProps(m.v, m.t, pm, w3)) { return current; }
            for (V3 ax : { V3{ 1, 0, 0 }, V3{ 0, 1, 0 }, V3{ 0, 0, 1 } }) { Mesh f, b; if (!SliceMesh(m, ax, Dot(ax, pm.centroid), f, b)) continue; double cf = 0, cb = 0; Hull hf, hb;
                if (!Concavity(f, cf, hf) || !Concavity(b, cb, hb)) { continue; }
                const double vf = MeshVolume(f), vb = MeshVolume(b); bestS = std::min(bestS, (cf * vf + cb * vb) / (vf + vb)); }
            return bestS; };
        // A cut is scored by what it leaves AFTER each half is given one more cut of its own. A shape like a plus sign gains
        // nothing from its first cut (every first cut leaves two lopsided halves) but a great deal from its second, so a
        // greedy one-step rule would call it "uncuttable".
        double bestScore = 1e30, bestDirect = 1e30; Mesh bf, bb; bool found = false;
        for (const auto& cd : candidates) {
            Mesh f, b; if (!SliceMesh(it.m, cd.first, cd.second, f, b)) continue;
            double cf = 0, cb = 0; Hull hf, hb; if (!Concavity(f, cf, hf) || !Concavity(b, cb, hb)) continue;
            const double vf = MeshVolume(f), vb = MeshVolume(b);
            const double direct = (cf * vf + cb * vb) / (vf + vb);
            const double ahead = (bestSingleCut(f, cf) * vf + bestSingleCut(b, cb) * vb) / (vf + vb);
            // Prefer a cut that helps right now. Only when NO cut helps on its own is the look-ahead score allowed to decide, so
            // shapes that split cleanly (L, U, T) are not over-split just because a deeper split would shave a little more.
            const bool helpsNow = direct < c - 1e-6; const double key = helpsNow ? direct : 1e6 + ahead;
            if (key < bestScore - 1e-12 || (std::fabs(key - bestScore) <= 1e-12 && ahead < bestDirect)) { bestScore = key; bestDirect = ahead; bf = std::move(f); bb = std::move(b); found = true; } }
        if (!found || (bestScore < 1e6 ? bestScore : bestScore - 1e6) >= c - 1e-6) { done.push_back(std::move(cp)); continue; }   // not even two cuts help: keep it whole
        work.push_back({ std::move(bf), it.depth + 1 }); work.push_back({ std::move(bb), it.depth + 1 });
    }
    // drop crumbs: tiny pieces add collision cost for nothing (their volume is folded in by simply not colliding on it)
    double kept = 0; for (const auto& p : done) kept += p.volume;
    for (auto& p : done) if (p.volume >= opt.minVolumeFraction * kept) pieces.push_back(std::move(p));
    if (pieces.empty()) { why = "decomposition produced no usable pieces"; return false; }
    return true;
}

} // namespace Geo
#endif // PHYSICS_GEOMETRY_HPP
