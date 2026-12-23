// How much of every pixel a polygon covers.
#pragma once
#include <algorithm>
#include <cmath>
#include "engine.h"

namespace mosaic {

// Exact share of every pixel that a polygon covers, for the rows top to bottom and the columns left to right.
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
        if (x1 > x0) for (size_t i = 0; i < p.size(); i++) edge(p[i], p[(i + 1) % p.size()]);
        for (int y = y0; y < y1; y++) {
            float sum = 0, *q = &a_[(size_t)stride_ * (y - y0)];
            for (int x = 0; x < x1 - x0; x++) {
                sum += q[x];
                float v = std::fabs(sum);
                q[x] = v < .002f ? 0 : v > .998f ? 1 : v;
            }
            q[x1 - x0] = 0;
        }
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
    // Notes for every row how the area on the right of the edge changes from pixel to pixel.
    void edge(Pt a, Pt b) {
        if (a.y == b.y) return;
        const float dir = a.y < b.y ? 1.f : -1.f;
        if (dir < 0) std::swap(a, b);
        const float slope = (b.x - a.x) / (b.y - a.y);
        for (int y = std::max(y0, (int)std::floor(a.y)); y < std::min(y1, (int)std::ceil(b.y)); y++) {
            const float from = std::max((float)y, a.y), to = std::min((float)(y + 1), b.y), d = (to - from) * dir;
            float l = a.x + (from - a.y) * slope - (float)x0, r = a.x + (to - a.y) * slope - (float)x0;
            if (l > r) std::swap(l, r);
            const int width = x1 - x0, first = (int)std::floor(std::max(l, -1.f)), last = std::max(first, (int)std::ceil(std::min(r, (float)width)) - 1);
            float* q = &a_[(size_t)stride_ * (y - y0)];
            float before = 0;
            for (int x = std::max(0, first); x <= last && x < width; x++) {
                const float s = std::max(l, (float)x), e = std::min(r, (float)(x + 1));
                const float right = r - l < 1e-6f || (l >= (float)x && r <= (float)(x + 1)) ? (float)(x + 1) - (l + r) / 2
                                                  : ((s - l) + (e - s) * ((float)(x + 1) - (s + e) / 2)) / (r - l);
                q[x] += d * (right - before);
                before = right;
            }
            if (last + 1 < width) q[std::max(0, last + 1)] += d * (1 - before);
        }
    }
    int stride_;
    std::vector<float> a_;
};

}  // namespace mosaic
