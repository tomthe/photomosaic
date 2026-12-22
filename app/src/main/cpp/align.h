// Precise comparison of a photo with the target under one tile, and fine positioning of the photo.
#pragma once
#include "layout.h"

namespace mosaic {

// N x N samples of luma, chroma has half as many in both directions.
template <int N> class Aligner {
public:
    Aligner(const Context& c, const Tile& t);
    // Fills in cost and recolouring for the candidate's placement, then improves the placement with at most
    // the given number of Gauss-Newton steps.
    void refine(const Image& im, Candidate& c, int steps) const;

private:
    static constexpr int M = N / 2;
    struct alignas(32) Samples { float y[N * N], cb[M * M], cr[M * M], gx[N * N], gy[N * N]; };

    // One target channel under the visible part of the tile, split into mean, slope and the rest.
    template <int K> struct Channel {
        alignas(32) float centred[K * K];  // target minus mean, 0 where hidden
        float mean = 0, rest = 0;          // rest: variance that a slope doesn't explain
        float p1 = 0, p2 = 0;              // components along the slopes
    };
    // Visible samples and two orthonormal slopes across them.
    template <int K> struct Visible {
        alignas(32) float mask[K * K], e1[K * K], e2[K * K];
        float n = 0, u0 = 0, v0 = 0, a = 0, b = 0, q = 0;
        void slopes(float r1, float r2, float& x, float& y) const { y = r2 * b; x = r1 * a - y * q; }
    };
    template <int K> static void prepare(Visible<K>& v);
    template <int K> static void prepare(const Visible<K>& v, const float* t, Channel<K>& c);
    struct Fit { float var, error; };
    template <int K> static Fit fit(const Visible<K>& v, const Channel<K>& t, const float* s, float range, float slope,
                                    float gainLo, float gainHi, Recolor& rc, int channel);

    float judge(const Image& im, const Xform& x, Recolor& rc, Samples& s) const;
    // Best small change of the placement: centre in units of the scale, relative scale, angle.
    bool step(const Image& im, const Xform& x, const Recolor& rc, const Samples& s, float (&d)[4]) const;

    const Settings& s_;
    float aspect_, edge_ = 0, edgeX_ = 0, edgeY_ = 0, ng_ = 0;
    Visible<N> vy_;
    Visible<M> vc_;
    Channel<N> y_;
    Channel<M> cb_, cr_;
    alignas(32) float gx_[N * N], gy_[N * N], mg_[N * N];  // target gradient and where it counts
};

}  // namespace mosaic
