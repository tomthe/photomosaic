// Which crops of a photo are considered for a tile, and the fast search among them.
#pragma once
#include "descriptor.h"

namespace mosaic {

// Half of the bounding box of a tile of area 1, turned by theta.
void halfExtent(float theta, float aspect, float& ex, float& ey);
// Moves a placement so that the crop stays inside a w x h photo and within the zoom range.
void clampPlacement(Xform& x, int w, int h, float aspect, float zoomMax);

// Penalty for showing only a small part of a photo.
inline float cutPenalty(float share, float whole) { return whole * 160 * -std::log(std::clamp(share, .02f, 1.f)); }

// Crops of one photo with the same aspect ratio, laid out for vectorised comparison.
struct Shots {
    struct alignas(32) Block {
        float y[8], cb[8], cr[8], sx[8], sy[8], norm[8], bias[8];
        int8_t head[8 * HALF];  // first halves of the codes, interleaved for distances32
    };
    struct alignas(32) Tail { int8_t ac[HALF]; };
    int n = 0;
    std::vector<Block> blocks;
    std::vector<Tail> tails;
    std::vector<Xform> x;
    void clear() { n = 0; }
    void add(const Desc& d, const Xform& xf, float bias);
    void add(const Shots& from, int i);

private:
    Block& next();
};

class PhotoScanner {
public:
    // dense: with all tilt angles and zoom steps, for tiles whose shape is final.
    PhotoScanner(const Settings& s, const Coder& c, bool dense);
    bool load(const Image& im);
    // Either the upright crops or those at all other angles.
    void shots(float aspect, bool tilted, Shots& out);
    bool tilts() const { return views_.size() > 1; }

private:
    static constexpr int SIZE = 40;  // raster pixels along the longer side of a photo
    struct View { float theta, cs, sn; Raster r; bool ready; };
    void prepare(View& v);
    const Coder& coder_;
    Image im_;
    float lively_, whole_, step_, w_ = 0, h_ = 0, unit_ = 1;
    std::vector<View> views_;
    std::vector<float> zooms_;
    Projector rows_;
};

// What the scan needs to know about a tile.
struct Query {
    float y = 0, cb = 0, cr = 0, sx = 0, sy = 0, power = 0, norm = 0;
    Code code, mirrored;
    Query() = default;
    explicit Query(const Desc& d);
};

// Estimates how well a crop suits a tile after recolouring. Colour and brightness slope are free within the
// range of the recolouring, contrast may be adapted a little.
struct Metric {
    float rangeY, rangeC, slopeY, wY, wC, wS, gainLo, gainHi, perUnit;
    const uint8_t* slack;
    bool mirror;
    Metric(const Settings& s, const Coder& c);

    // Calls found(index, mirrored, cost) for the shots of one block that cost at most limit, which the
    // callback may lower. Inlined so that the constants are only loaded once per search.
    template <class F> __attribute__((always_inline)) void block(const Query& q, const Shots& s, int b, const float& limit, const F& found) const {
        const Shots::Block& k = s.blocks[b];
        auto over = [](v8f d, float free) { d = max8(abs8(d) - free, v8f{}); return d * d; };
        const v8f base = load8(k.bias) + wY * over(load8(k.y) - q.y, rangeY) +
                         wC * (over(load8(k.cb) - q.cb, rangeC) + over(load8(k.cr) - q.cr, rangeC)) +
                         wS * over(load8(k.sy) - q.sy, slopeY);
        // Codes are at least as far apart as their lengths differ.
        const v8f n = load8(k.norm), gap = max8(max8(q.norm - gainHi * n, gainLo * n - q.norm), v8f{}), near = perUnit * gap * gap;
        for (int side = 0; side <= (int)mirror; side++) {
            const Code& code = side ? q.mirrored : q.code;
            v8f d = base + wS * over(load8(k.sx) - (side ? -q.sx : q.sx), slopeY);
            unsigned m = atMost(d + near, limit);
            if (!m) continue;
            // The best contrast change follows from the distance and both lengths.
            const v8f power = n * n, dot = .5f * (power + q.power - distances32(code.ac, k.head));
            const v8f gain = min8(max8(dot / (power + 1.f), splat8(gainLo)), splat8(gainHi));
            d += perUnit * max8(q.power + gain * (gain * power - 2.f * dot), v8f{});
            for (m &= atMost(d, limit); m; m &= m - 1) {
                const int lane = __builtin_ctz(m), i = b * 8 + lane;
                const float v = d[lane] + perUnit * (float)distance32(code.ac + HALF, s.tails[i].ac, slack);
                if (v <= limit) found(i, side == 1, v);
            }
        }
    }

    // Index of the best shot that costs at most limit, or -1. Lowers limit to its cost.
    int best(const Query& q, const Shots& s, float& limit, bool& mirrored) const {
        int best = -1;
        for (int b = 0; b * 8 < s.n; b++)
            block(q, s, b, limit, [&](int i, bool side, float v) {
                if (best < 0 || v < limit) { limit = v; best = i; mirrored = side; }
            });
        return best;
    }
};

}  // namespace mosaic
