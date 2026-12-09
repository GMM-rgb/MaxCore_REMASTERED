// =========================================================================
// inline_headers/physics/autofit.hpp : choose a collision shape for a mesh without being told how
// =========================================================================
// Given a mesh's vertices (and optionally its triangles) this decides what collider to use:
//   * a SPHERE if the mesh is close to round,
//   * a BOX (oriented along the mesh's own principal axes, so a rotated or slanted object still gets a tight box) if the mesh is close to one,
//   * otherwise the convex HULL,
//   * and, if triangles are given and the mesh is clearly NOT convex, a set of convex PIECES (convex decomposition).
// "Close to" is measured, not guessed: the mesh's exact volume (from its convex hull) is compared with the candidate's volume, and a simpler
// shape is chosen only when it wastes less than `tolerance` of its own volume. A sphere or box is faster to collide and has an exact formula,
// so it is preferred when it fits; the hull is the safe default.
#ifndef PHYSICS_AUTOFIT_HPP
#define PHYSICS_AUTOFIT_HPP

#include "geometry.hpp"
#include <vector>
#include <string>

namespace AutoFit {
using namespace Geo;

enum class Kind { Sphere, Box, Hull, Compound, Failed };

struct Result {
    Kind kind = Kind::Failed;
    std::string why;                    // for Failed: the reason. For others: a one-line note on what was chosen and why
    // Sphere
    V3 sphereCenter; float sphereRadius = 0;
    // Box: centre and orientation in the MESH's coordinates
    OrientedBox box;
    // Hull: the points to build it from
    std::vector<V3> hullPoints;
    // Compound: each piece is a convex hull's vertices (mesh coordinates)
    std::vector<std::vector<V3>> pieces;
    float hullVolume = 0;               // the mesh's convex hull volume, for reporting
};

struct Options {
    float boxTolerance = 0.06f;         // use a box if it wastes at most this fraction of its own volume beyond the hull
    float sphereTolerance = 0.18f;      // same, for a sphere. A coarse mesh of a ball is genuinely 7-11% smaller than its bounding sphere (measured: 400 points 10.8%, 120 points 26%), and a sphere collider rolls smoothly where a faceted hull clicks, so the gap between "round" (under ~20% waste) and "not round" (over ~40%) is wide enough to allow this
    float maxConcavity = 0.12f;         // a mesh whose hull wastes more than this is decomposed into convex pieces (needs triangles)
    bool allowPrimitives = true;        // false: only ever hull or compound
    bool allowDecompose = true;
};

inline Result Choose(const std::vector<V3>& vertices, const std::vector<Tri>* tris, const Options& opt = Options()) {
    Result r;
    Hull hull; std::string why;
    if (!ConvexHull(vertices, hull, why)) { r.why = why; return r; }
    MassProps mp; if (!ComputeMassProps(hull.vertices, hull.faces, mp, why)) { r.why = why; return r; }
    r.hullVolume = (float)mp.volume;

    // Concave? Compare the mesh's own volume to its hull's. Only meaningful for a closed mesh, so it needs triangles.
    if (opt.allowDecompose && tris && !tris->empty()) {
        Mesh m; m.v = vertices; m.t = *tris;
        const double meshVol = MeshVolume(m);
        if (meshVol > 1e-12 && mp.volume > 1e-12) {
            const double concavity = 1.0 - meshVol / mp.volume;       // 0 = convex, larger = the hull wastes more
            if (concavity > opt.maxConcavity) {
                std::vector<ConvexPiece> pcs; DecomposeOptions dopt; dopt.maxConcavity = opt.maxConcavity;   // the same bar that decided "this is concave" decides when a piece is convex enough (0.05 here split a plain L into 10 pieces, several of them slivers; 0.12 gives the 2 it is)
                std::string dwhy;
                if (DecomposeConvex(m, dopt, pcs, dwhy) && pcs.size() > 1) {
                    for (const ConvexPiece& p : pcs) r.pieces.push_back(p.hull.vertices);
                    r.kind = Kind::Compound; r.why = "concave mesh (its hull is " + std::to_string((int)(concavity * 100)) + "% empty): split into " + std::to_string(pcs.size()) + " convex pieces";
                    return r;
                }
            }
        }
    }

    if (opt.allowPrimitives) {
        BoundSphere s; std::string swhy; OrientedBox b; std::string bwhy;
        const bool haveS = FitSphere(vertices, s, swhy), haveB = FitOrientedBox(vertices, b, bwhy);
        const float hv = (float)mp.volume;
        const float sphereVol = haveS ? 4.0f / 3.0f * 3.14159265f * s.radius * s.radius * s.radius : 1e30f;
        const float boxVol = haveB ? b.volume() : 1e30f;
        const float sphereWaste = haveS ? (sphereVol - hv) / sphereVol : 1.0f, boxWaste = haveB ? (boxVol - hv) / boxVol : 1.0f;
        // prefer whichever is tighter, if it is tight enough; a box beats a sphere when both qualify and the box is tighter
        const bool boxOk = haveB && boxWaste <= opt.boxTolerance, sphereOk = haveS && sphereWaste <= opt.sphereTolerance;
        if (boxOk && (!sphereOk || boxVol <= sphereVol)) { r.kind = Kind::Box; r.box = b; r.why = "box fits tightly (wastes " + std::to_string((int)(boxWaste * 100)) + "% of its volume)"; return r; }
        if (sphereOk) { r.kind = Kind::Sphere; r.sphereCenter = s.center; r.sphereRadius = s.radius; r.why = "sphere fits tightly (wastes " + std::to_string((int)(sphereWaste * 100)) + "% of its volume)"; return r; }
    }
    r.kind = Kind::Hull; r.hullPoints = vertices; r.why = "convex hull (no primitive fits closely enough)";
    return r;
}

} // namespace AutoFit
#endif
