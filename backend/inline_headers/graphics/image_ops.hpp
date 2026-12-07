// =========================================================================
// image_ops.hpp : alpha-correct image resize / rotate / crop / flip
// =========================================================================
// Every function here takes and returns straight-alpha AARRGGBB pixels (the engine's image format) but does ALL
// its arithmetic in PREMULTIPLIED alpha.
//
// WHY. Averaging straight colour channels independently is wrong at an edge: a fully transparent pixel still carries a
// colour (white, gray, whatever the art tool wrote) and a plain average drags that hidden colour into the visible
// edge. That is the light or gray "outline" left behind when a sprite is scaled. Weighting each pixel's colour by its
// alpha first means a transparent pixel contributes nothing, so the edge keeps the sprite's own colour.
// Output is converted back to straight alpha, and a pixel that ends fully transparent is written as 0x00000000, so the
// hidden colour never travels from one image to the next.
//
// SHRINKING uses an exact area average (a box filter over every source pixel a destination pixel covers), not a
// 2x2 bilinear tap, so big reductions do not alias or shimmer. ENLARGING uses bilinear (or nearest if asked).
//
// No allocation beyond the output buffer and one small row buffer; sizes are validated by the caller.
// =========================================================================
#ifndef IMAGE_OPS_HPP
#define IMAGE_OPS_HPP

#include <cstdint>
#include <cstddef>
#include <cmath>
#include <vector>
#include <iostream>
#include <algorithm>

namespace ImageOps {

enum class Filter { Nearest, Bilinear, Area };       // Area is the default when shrinking

struct Image {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels;                      // AARRGGBB, straight alpha, row-major, top row first
};

static constexpr long long kMaxPixels = 1LL << 28;     // same cap as the image registry

// One pixel in premultiplied float form. Colour channels are 0..255 already multiplied by alpha (0..1).
struct Px { float a, r, g, b; };

inline Px Load(uint32_t c) {
    const float a = (float)((c >> 24) & 255) * (1.0f / 255.0f);
    return { a, (float)((c >> 16) & 255) * a, (float)((c >> 8) & 255) * a, (float)(c & 255) * a };
}
inline uint32_t Store(const Px& p) {
    if (!(p.a > 0.0019f)) return 0u;                    // fully transparent: no hidden colour is carried forward
    const float inv = 1.0f / p.a;
    auto ch = [&](float v) { const int i = (int)std::lround(v * inv); return (uint32_t)(i < 0 ? 0 : i > 255 ? 255 : i); };
    int ia = (int)std::lround(p.a * 255.0f); ia = ia < 0 ? 0 : ia > 255 ? 255 : ia;
    return ((uint32_t)ia << 24) | (ch(p.r) << 16) | (ch(p.g) << 8) | ch(p.b);
}
inline Px Add(const Px& x, const Px& y, float w) { return { x.a + y.a * w, x.r + y.r * w, x.g + y.g * w, x.b + y.b * w }; }
inline Px Scale(const Px& x, float w) { return { x.a * w, x.r * w, x.g * w, x.b * w }; }

inline uint32_t At(const Image& s, int x, int y) {      // clamped fetch
    x = x < 0 ? 0 : x >= s.width ? s.width - 1 : x; y = y < 0 ? 0 : y >= s.height ? s.height - 1 : y;
    return s.pixels[(size_t)y * (size_t)s.width + (size_t)x];
}
// Same, but outside the image is fully transparent (used by rotation, where the corners are empty, not edge-stretched).
inline Px AtOrClear(const Image& s, int x, int y) {
    if (x < 0 || y < 0 || x >= s.width || y >= s.height) return { 0, 0, 0, 0 };
    return Load(s.pixels[(size_t)y * (size_t)s.width + (size_t)x]);
}

// ------------------------------------------------------------------ resize

// Returns false for a bad size. `out` is only written on success.
inline bool Resize(const Image& src, int dw, int dh, Filter filter, Image& out) {
    if (src.width <= 0 || src.height <= 0 || dw <= 0 || dh <= 0) return false;
    if ((long long)dw * dh > kMaxPixels || src.pixels.size() < (size_t)src.width * (size_t)src.height) return false;
    Image r; r.width = dw; r.height = dh; r.pixels.resize((size_t)dw * (size_t)dh);
    const float sx = (float)src.width / (float)dw, sy = (float)src.height / (float)dh;
    const bool shrinkingX = sx > 1.0f, shrinkingY = sy > 1.0f;

    if (filter == Filter::Nearest) {
        for (int y = 0; y < dh; ++y) {
            const int yy = std::min(src.height - 1, (int)((y + 0.5f) * sy));
            for (int x = 0; x < dw; ++x) r.pixels[(size_t)y * dw + x] = At(src, std::min(src.width - 1, (int)((x + 0.5f) * sx)), yy);
        }
    } else {
        for (int y = 0; y < dh; ++y) {
            // vertical footprint of this destination row in source space
            const float fy0 = y * sy, fy1 = (y + 1) * sy;
            for (int x = 0; x < dw; ++x) {
                const float fx0 = x * sx, fx1 = (x + 1) * sx;
                Px acc{0, 0, 0, 0};
                if (filter == Filter::Area && (shrinkingX || shrinkingY)) {
                    // exact area average over the covered source pixels (partial coverage at the borders)
                    const int ix0 = (int)std::floor(fx0), ix1 = std::min(src.width, (int)std::ceil(fx1));
                    const int iy0 = (int)std::floor(fy0), iy1 = std::min(src.height, (int)std::ceil(fy1));
                    float total = 0;
                    for (int iy = iy0; iy < iy1; ++iy) {
                        const float wy = std::min(fy1, (float)(iy + 1)) - std::max(fy0, (float)iy);
                        if (wy <= 0) continue;
                        for (int ix = ix0; ix < ix1; ++ix) {
                            const float wx = std::min(fx1, (float)(ix + 1)) - std::max(fx0, (float)ix);
                            if (wx <= 0) continue;
                            const float w = wx * wy; acc = Add(acc, Load(src.pixels[(size_t)iy * src.width + ix]), w); total += w;
                        }
                    }
                    if (total > 0) acc = Scale(acc, 1.0f / total);
                } else {
                    // bilinear: sample at the destination pixel centre
                    const float u = (x + 0.5f) * sx - 0.5f, v = (y + 0.5f) * sy - 0.5f;
                    const int x0 = (int)std::floor(u), y0 = (int)std::floor(v); const float tx = u - (float)x0, ty = v - (float)y0;
                    const Px p00 = Load(At(src, x0, y0)), p10 = Load(At(src, x0 + 1, y0)), p01 = Load(At(src, x0, y0 + 1)), p11 = Load(At(src, x0 + 1, y0 + 1));
                    acc = Add(Add(Scale(p00, (1 - tx) * (1 - ty)), p10, tx * (1 - ty)), Add(Scale(p01, (1 - tx) * ty), p11, tx * ty), 1.0f);
                }
                r.pixels[(size_t)y * dw + x] = Store(acc);
            }
        }
    }
    out = std::move(r);
    return true;
}

// ------------------------------------------------------------------ crop / flip

inline bool Crop(const Image& src, int x, int y, int w, int h, Image& out) {
    if (src.width <= 0 || w <= 0 || h <= 0 || (long long)w * h > kMaxPixels) return false;
    Image r; r.width = w; r.height = h; r.pixels.assign((size_t)w * (size_t)h, 0u);        // outside the source stays transparent
    for (int j = 0; j < h; ++j) {
        const int sy = y + j; if (sy < 0 || sy >= src.height) continue;
        for (int i = 0; i < w; ++i) { const int sx = x + i; if (sx >= 0 && sx < src.width) r.pixels[(size_t)j * w + i] = src.pixels[(size_t)sy * src.width + sx]; }
    }
    out = std::move(r); return true;
}

inline void Flip(const Image& src, bool horizontal, bool vertical, Image& out) {
    Image r; r.width = src.width; r.height = src.height; r.pixels.resize(src.pixels.size());
    for (int y = 0; y < src.height; ++y) for (int x = 0; x < src.width; ++x)
        r.pixels[(size_t)y * src.width + x] = src.pixels[(size_t)(vertical ? src.height - 1 - y : y) * src.width + (horizontal ? src.width - 1 - x : x)];
    out = std::move(r);
}

// ------------------------------------------------------------------ rotate

// Rotates by `radians` (positive = clockwise on screen) about the image centre. With `expand` the result is big enough to
// hold the whole rotated picture; otherwise it keeps the source size and the corners are clipped. Empty corners are fully
// transparent. A right angle is done exactly by moving pixels, with no resampling and so no softening.
inline bool Rotate(const Image& src, float radians, bool expand, Filter filter, Image& out) {
    if (src.width <= 0 || src.height <= 0 || !std::isfinite(radians)) return false;
    const float twoPi = 6.28318530718f;
    float t = std::fmod(radians, twoPi); if (t < 0) t += twoPi;
    const float quarter = 1.57079632679f;
    const int q = (int)std::lround(t / quarter);
    if (std::fabs(t - (float)q * quarter) < 1e-4f && (q % 4 == 0 || expand || src.width == src.height)) {
        const int turns = q % 4;
        if (turns == 0) { out = src; return true; }
        const int W = src.width, H = src.height;
        Image r; r.width = (turns == 2) ? W : H; r.height = (turns == 2) ? H : W; r.pixels.resize((size_t)r.width * r.height);
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
            int nx, ny;
            if (turns == 1) { nx = H - 1 - y; ny = x; }                    // 90 degrees clockwise
            else if (turns == 2) { nx = W - 1 - x; ny = H - 1 - y; }
            else { nx = y; ny = W - 1 - x; }                               // 270 degrees clockwise
            r.pixels[(size_t)ny * r.width + nx] = src.pixels[(size_t)y * W + x];
        }
        out = std::move(r); return true;
    }
    const float c = std::cos(radians), s = std::sin(radians);
    const float W = (float)src.width, H = (float)src.height;
    int dw = src.width, dh = src.height;
    if (expand) { dw = (int)std::ceil(std::fabs(W * c) + std::fabs(H * s) - 1e-3f); dh = (int)std::ceil(std::fabs(W * s) + std::fabs(H * c) - 1e-3f); }
    if (dw <= 0 || dh <= 0 || (long long)dw * dh > kMaxPixels) return false;
    Image r; r.width = dw; r.height = dh; r.pixels.resize((size_t)dw * (size_t)dh);
    const float scx = (W - 1) * 0.5f, scy = (H - 1) * 0.5f, dcx = (dw - 1) * 0.5f, dcy = (dh - 1) * 0.5f;
    for (int y = 0; y < dh; ++y) for (int x = 0; x < dw; ++x) {
        // inverse map: where in the source does this destination pixel come from?
        const float ex = (float)x - dcx, ey = (float)y - dcy;
        const float u = c * ex + s * ey + scx, v = -s * ex + c * ey + scy;
        Px acc;
        if (filter == Filter::Nearest) acc = AtOrClear(src, (int)std::lround(u), (int)std::lround(v));
        else {
            const int x0 = (int)std::floor(u), y0 = (int)std::floor(v); const float tx = u - (float)x0, ty = v - (float)y0;
            acc = Add(Add(Scale(AtOrClear(src, x0, y0), (1 - tx) * (1 - ty)), AtOrClear(src, x0 + 1, y0), tx * (1 - ty)),
                      Add(Scale(AtOrClear(src, x0, y0 + 1), (1 - tx) * ty), AtOrClear(src, x0 + 1, y0 + 1), tx * ty), 1.0f);
        }
        r.pixels[(size_t)y * dw + x] = Store(acc);
    }
    out = std::move(r); return true;
}

} // namespace ImageOps
#endif // IMAGE_OPS_HPP
