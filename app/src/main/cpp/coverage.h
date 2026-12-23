// How much of every pixel a polygon covers.
#pragma once
#include <algorithm>
#include <cmath>
#include "engine.h"

namespace mosaic {

// Exact share of every pixel that a polygon covers, for the rows top to bottom and the columns left to right. It is
// added up in whole numbers, so that it doesn't depend on this window.
class Coverage {
public:
    int x0, x1, y0, y1;

    Coverage(const std::vector<Pt>& p, int top, int bottom, int left, int right) {
        float l = 1e9f, r = -1e9f, t = 1e9f, b = -1e9f;
        for (const Pt& v : p) { l = std::min(l, v.x); r = std::max(r, v.x); t = std::min(t, v.y); b = std::max(b, v.y); }
        x0 = std::max(left, (int)std::floor(std::max(l, -1e9f))); x1 = std::max(x0, std::min(right, (int)std::ceil(std::min(r, 1e9f))));
        y0 = std::max(top, (int)std::floor(std::max(t, -1e9f))); y1 = std::max(y0, std::min(bottom, (int)std::ceil(std::min(b, 1e9f))));
        stride_ = x1 - x0 + 8;  // room to read whole vectors
        a_.assign((size_t)stride_ * (y1 - y0), 0);
        if (x1 == x0) return;
        steps_.assign(a_.size(), 0);
        for (size_t i = 0; i < p.size(); i++) edge(p[i], p[(i + 1) % p.size()]);
        for (int y = y0; y < y1; y++) {
            const size_t at = (size_t)stride_ * (y - y0);
            int32_t sum = 0;
            for (int x = 0; x < x1 - x0; x++) {
                sum += steps_[at + x];
                const int32_t v = std::abs(sum);
                a_[at + x] = v < ONE / 500 ? 0 : v > ONE - ONE / 500 ? 1 : (float)v / ONE;
            }
        }
        steps_ = {};
    }
    const float* row(int y) const { return &a_[(size_t)stride_ * (y - y0)]; }
    // Keeps only what another polygon covers as well.
    void clip(const Coverage& o) {
        for (int y = y0; y < y1; y++) {
            float* q = &a_[(size_t)stride_ * (y - y0)];
            const float* p = y >= o.y0 && y < o.y1 ? o.row(y) - o.x0 : nullptr;
            for (int x = x0; x < x1; x++) q[x - x0] *= p && x >= o.x0 && x < o.x1 ? p[x] : 0;
        }
    }

private:
    static constexpr int32_t ONE = 1 << 16;

    // Notes for every row how the area on the right of the edge changes from pixel to pixel.
    void edge(Pt a, Pt b) {
        if (a.y == b.y) return;
        const float dir = a.y < b.y ? (float)ONE : -(float)ONE;
        if (dir < 0) std::swap(a, b);
        const float slope = (b.x - a.x) / (b.y - a.y);
        for (int y = std::max(y0, (int)std::floor(a.y)); y < std::min(y1, (int)std::ceil(b.y)); y++) {
            const float from = std::max((float)y, a.y), to = std::min((float)(y + 1), b.y), d = (to - from) * dir;
            float l = a.x + (from - a.y) * slope, r = a.x + (to - a.y) * slope;
            if (l > r) std::swap(l, r);
            const int first = std::max(x0, (int)std::floor(std::max(l, (float)x0 - 1))), last = (int)std::ceil(std::min(r, (float)x1)) - 1;
            int32_t* q = &steps_[(size_t)stride_ * (y - y0)];
            int32_t before = 0;
            int x = first;
            for (; x <= last && x < x1; x++) {
                const float s = std::max(l, (float)x), e = std::min(r, (float)(x + 1));
                const float right = r - l < 1e-6f || (l >= (float)x && r <= (float)(x + 1)) ? (float)(x + 1) - (l + r) / 2
                                                  : ((s - l) + (e - s) * ((float)(x + 1) - (s + e) / 2)) / (r - l);
                const int32_t v = (int32_t)std::lrintf(d * right);
                q[x - x0] += v - before;
                before = v;
            }
            if (x < x1) q[x - x0] += (int32_t)std::lrintf(d) - before;
        }
    }
    int stride_;
    std::vector<int32_t> steps_;
    std::vector<float> a_;
};

}  // namespace mosaic
