// =========================================================================
// inline_headers/physics/hull_build.hpp : turn any vertex cloud or mesh into a collision hull the engine can trust
// =========================================================================
// What the old Shape::SetHull did: take the given vertices on faith, derive face normals and edge directions from the faces it was
// handed, keep nothing else. A non-convex mesh, interior vertices, or a mesh centred away from its balance point all silently gave
// wrong collision and wrong rotation.
// What this does: build the TRUE convex hull of the vertices (geometry.hpp), merge coplanar triangles into polygons (a cube face is
// one square, which the contact manifold needs to clip), and compute exact volume, centre of mass and inertia tensor.
#ifndef PHYSICS_HULL_BUILD_HPP
#define PHYSICS_HULL_BUILD_HPP

#include "geometry.hpp"
#include <vector>
#include <string>
#include <cmath>
#include <algorithm>
#include <map>

namespace HullBuild {

struct Built {
    std::vector<Geo::V3> vertices;                 // hull vertices, re-centred on the centre of mass
    std::vector<std::vector<int>> faces;           // merged polygons, counter-clockwise from outside
    Geo::V3 centerOfMass;                          // where the original coordinates' balance point was (subtracted from every vertex)
    float volume = 0;
    float inertia[3][3] = {};                      // about the centre of mass, density 1, in the mesh axes
    Geo::V3 halfExtents;                           // axis-aligned half size of the re-centred hull
};

// Merge triangles that lie in the same plane (and touch) into one polygon, keeping the outline in order.
inline std::vector<std::vector<int>> MergeCoplanar(const Geo::Hull& h, float angleTol = 1e-3f) {
    const int nt = (int)h.faces.size(); std::vector<Geo::V3> nrm(nt); std::vector<float> off(nt);
    for (int i = 0; i < nt; ++i) { const Geo::V3 a = h.vertices[h.faces[i].a], b = h.vertices[h.faces[i].b], c = h.vertices[h.faces[i].c]; nrm[i] = Geo::Norm(Geo::Cross(b - a, c - a)); off[i] = Geo::Dot(nrm[i], a); }
    std::vector<int> group(nt, -1); int ng = 0;
    float scale = 0; for (const auto& v : h.vertices) scale = std::max({ scale, std::fabs(v.x), std::fabs(v.y), std::fabs(v.z) }); const float dTol = std::max(1e-6f, scale * 1e-4f);
    for (int i = 0; i < nt; ++i) {
        if (group[i] >= 0) continue;
        group[i] = ng;
        for (int j = i + 1; j < nt; ++j) { if (group[j] < 0 && Geo::Dot(nrm[i], nrm[j]) > 1.0f - angleTol && std::fabs(off[i] - off[j]) < dTol) group[j] = ng; }
        ++ng;
    }
    std::vector<std::vector<int>> polys;
    for (int g = 0; g < ng; ++g) {
        // outline = directed edges that appear in this group's triangles WITHOUT their reverse in the same group
        std::map<std::pair<int, int>, int> cnt; for (int i = 0; i < nt; ++i) if (group[i] == g) { const auto& t = h.faces[i]; cnt[{ t.a, t.b }]++; cnt[{ t.b, t.c }]++; cnt[{ t.c, t.a }]++; }
        std::map<int, int> next; for (auto& kv : cnt) if (!cnt.count({ kv.first.second, kv.first.first })) next[kv.first.first] = kv.first.second;
        if (next.empty()) continue; std::vector<int> loop; int start = next.begin()->first, cur = start; int guard = 0;
        do { loop.push_back(cur); auto it = next.find(cur); if (it == next.end()) { loop.clear(); break; } cur = it->second; } while (cur != start && ++guard < 100000);
        if (loop.size() >= 3) polys.push_back(std::move(loop));
    }
    // drop collinear vertices from each outline so a square stays a four-sided polygon
    for (auto& p : polys) { bool again = true; while (again && p.size() > 3) { again = false; for (size_t i = 0; i < p.size(); ++i) { const Geo::V3 a = h.vertices[p[(i + p.size() - 1) % p.size()]], b = h.vertices[p[i]], c = h.vertices[p[(i + 1) % p.size()]];
        const Geo::V3 ab = b - a, bc = c - b; const float la = Geo::Len(ab), lb = Geo::Len(bc); if (la < 1e-12f || lb < 1e-12f || Geo::Len(Geo::Cross(ab, bc)) <= 1e-4f * la * lb) { p.erase(p.begin() + i); again = true; break; } } } }
    return polys;
}

inline bool Build(const std::vector<Geo::V3>& points, Built& out, std::string& why) {
    Geo::Hull h; if (!Geo::ConvexHull(points, h, why)) return false;
    Geo::MassProps mp; if (!Geo::ComputeMassProps(h.vertices, h.faces, mp, why)) return false;
    if (mp.insideOut) for (auto& t : h.faces) std::swap(t.b, t.c);
    out.centerOfMass = mp.centroid; out.volume = mp.volume; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) out.inertia[i][j] = mp.inertia[i][j];
    for (auto& v : h.vertices) v = v - mp.centroid;
    out.vertices = h.vertices; out.faces = MergeCoplanar(h);
    Geo::V3 lo = out.vertices[0], hi = out.vertices[0]; for (const auto& v : out.vertices) { lo = { std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z) }; hi = { std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z) }; }
    out.halfExtents = (hi - lo) * 0.5f;
    return !out.faces.empty();
}

} // namespace HullBuild
#endif
