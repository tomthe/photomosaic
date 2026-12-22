#include "align.h"

namespace mosaic {

namespace {
inline float square(float v) { return v * v; }
inline float at(int i, int n) { return (2 * i + 1.f) / n - 1; }

// Smooths an n x n grid with weights 1 2 1 in both directions.
void blur(float* v, int n) {
    float line[34];  // for up to 32
    for (int j = 0; j < n; j++) {
        float* r = v + j * n;
        std::memcpy(line + 1, r, n * sizeof *r);
        line[0] = r[0]; line[n + 1] = r[n - 1];
        for (int i = 0; i < n; i += 8) store8(r + i, .25f * (load8(line + i) + load8(line + i + 2)) + .5f * load8(line + i + 1));
    }
    for (int i = 0; i < n; i += 8) {
        v8f above = load8(v + i), here = above;
        for (int j = 0; j < n; j++) {
            v8f below = j + 1 < n ? load8(v + (j + 1) * n + i) : here;
            store8(v + j * n + i, .25f * (above + below) + .5f * here);
            above = here; here = below;
        }
    }
}

// Central differences; only samples with a neighbour on every side are meaningful.
void gradient(const float* v, int n, float* gx, float* gy) {
    for (int k = 0; k < n; k++) gx[k] = gy[k] = gx[n * n - 1 - k] = gy[n * n - 1 - k] = 0;
    for (int k = n; k < n * n - n; k += 8) {
        store8(gx + k, load8(v + k + 1) - load8(v + k - 1));
        store8(gy + k, load8(v + k + n) - load8(v + k - n));
    }
}
}  // namespace

template <int N> template <int K> void Aligner<N>::prepare(Visible<K>& v) {
    double n = 0, u0 = 0, v0 = 0, uu = 0, uv = 0, vv = 0;
    for (int k = 0; k < K * K; k++) { n += v.mask[k]; u0 += v.mask[k] * at(k % K, K); v0 += v.mask[k] * at(k / K, K); }
    u0 /= n; v0 /= n;
    for (int k = 0; k < K * K; k++) {
        double x = at(k % K, K) - u0, y = at(k / K, K) - v0;
        uu += v.mask[k] * x * x; uv += v.mask[k] * x * y; vv += v.mask[k] * y * y;
    }
    v.n = (float)n; v.u0 = (float)u0; v.v0 = (float)v0;
    v.q = uu > .01 ? (float)(uv / uu) : 0;
    v.a = uu > .01 ? (float)(1 / std::sqrt(uu)) : 0;
    double rest = vv - uv * v.q;
    v.b = rest > .01 ? (float)(1 / std::sqrt(rest)) : 0;
    for (int k = 0; k < K * K; k++) {
        float x = at(k % K, K) - v.u0, y = at(k / K, K) - v.v0;
        v.e1[k] = v.mask[k] * x * v.a;
        v.e2[k] = v.mask[k] * (y - v.q * x) * v.b;
    }
}

template <int N> template <int K> void Aligner<N>::prepare(const Visible<K>& v, const float* t, Channel<K>& c) {
    for (int k = 0; k < K * K; k++) c.mean += v.mask[k] * t[k];
    c.mean /= v.n;
    for (int k = 0; k < K * K; k++) {
        float d = c.centred[k] = v.mask[k] * (t[k] - c.mean);
        c.rest += d * d; c.p1 += d * v.e1[k]; c.p2 += d * v.e2[k];
    }
    c.rest = std::max(0.f, (c.rest - c.p1 * c.p1 - c.p2 * c.p2) / v.n);
}

// Finds gain, shift and slope that bring a channel as close as allowed to the target. The remaining squared
// error follows from a few sums over the samples.
template <int N> template <int K>
typename Aligner<N>::Fit Aligner<N>::fit(const Visible<K>& v, const Channel<K>& t, const float* s, float range, float slope,
                                         float gainLo, float gainHi, Recolor& rc, int channel) {
    v8f sum{}, sq{}, cross{}, a{}, b{};
    for (int k = 0; k < K * K; k += 8) {
        v8f x = load8(s + k) - 128.f, m = x * load8(v.mask + k);
        sum += m; sq += m * x; cross += x * load8(t.centred + k); a += x * load8(v.e1 + k); b += x * load8(v.e2 + k);
    }
    const float n = 1 / v.n, mean = sum8(sum) * n, p1 = sum8(a), p2 = sum8(b);
    const float var = std::max(0.f, sum8(sq) * n - mean * mean);
    const float rest = std::max(0.f, var - (p1 * p1 + p2 * p2) * n), cov = (sum8(cross) - p1 * t.p1 - p2 * t.p2) * n;
    const float gain = std::clamp(cov / (rest + 1), gainLo, gainHi);
    const float off = t.mean - mean - 128, shift = std::clamp(off, -range, range);
    const float r1 = t.p1 - gain * p1, r2 = t.p2 - gain * p2;
    float x, y;
    v.slopes(r1, r2, x, y);
    const float part = std::min(1.f, slope / (std::fabs(x) + std::fabs(y) + 1e-6f));
    x *= part; y *= part;
    if (channel == 0) { rc.gain = gain; rc.meanY = mean + 128; }
    rc.slopeX[channel] = x; rc.slopeY[channel] = y;
    rc.shift[channel] = shift - x * v.u0 - y * v.v0;
    return {var, square(off - shift) + square(1 - part) * (r1 * r1 + r2 * r2) * n +
                     std::max(0.f, gain * gain * rest - 2 * gain * cov + t.rest)};
}

template <int N> Aligner<N>::Aligner(const Context& c, const Tile& t) : s_(c.s), aspect_(t.w / t.h) {
    alignas(32) float y[N * N], cb[M * M], cr[M * M];
    float cs = std::cos(t.angle), sn = std::sin(t.angle);
    sampleGrid(c.target, t.cx, t.cy, cs * t.w, sn * t.w, -sn * t.h, cs * t.h, N, N, y, cb, cr);
    blur(y, N);
    auto visible = [&](int n, float* m) {
        float count = 0;
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++) count += m[j * n + i] = tileVisible(t, (i + .5f) / n - .5f, (j + .5f) / n - .5f, c.target.w, c.target.h);
        if (count < 4) std::fill(m, m + n * n, 1.f);
    };
    visible(N, vy_.mask); visible(M, vc_.mask);
    prepare(vy_); prepare(vc_);
    prepare(vy_, y, y_); prepare(vc_, cb, cb_); prepare(vc_, cr, cr_);

    gradient(y, N, gx_, gy_);
    // The contrast along a tile's own outline is made by its neighbour, the photo need not show it.
    auto inner = [&](const float* m) {
        ng_ = 0;
        for (int k = 0; k < N * N; k++) {
            int i = k % N, j = k / N;
            mg_[k] = i > 0 && j > 0 && i < N - 1 && j < N - 1 && (!m || (m[k] && m[k - 1] && m[k + 1] && m[k - N] && m[k + N]));
            ng_ += mg_[k];
        }
        return ng_ >= 4;
    };
    if (!inner(vy_.mask)) inner(nullptr);
    for (int k = 0; k < N * N; k++) {
        edge_ += mg_[k] * (gx_[k] * gx_[k] + gy_[k] * gy_[k]) / ng_;
        edgeX_ += mg_[k] * gx_[k] / ng_; edgeY_ += mg_[k] * gy_[k] / ng_;
    }
}

template <int N> float Aligner<N>::judge(const Image& im, const Xform& x, Recolor& rc, Samples& s) const {
    const float ra = std::sqrt(aspect_), w = x.s * ra, h = x.s / ra, c = std::cos(x.theta), q = std::sin(x.theta);
    const float m = x.mirror ? -1.f : 1.f;
    sampleGrid(im, x.cx, x.cy, m * c * w, m * q * w, -q * h, c * h, N, N, s.y, s.cb, s.cr);
    blur(s.y, N);
    Fit y = fit(vy_, y_, s.y, s_.rangeY(), s_.slopeY(), s_.gainLo(), s_.gainHi(), rc, 0);
    float chroma = fit(vc_, cb_, s.cb, s_.rangeC(), s_.slopeC(), 1, 1, rc, 1).error +
                   fit(vc_, cr_, s.cr, s_.rangeC(), s_.slopeC(), 1, 1, rc, 2).error;

    gradient(s.y, N, s.gx, s.gy);
    v8f sq{}, cross{}, sx{}, sy{};
    for (int k = N; k < N * N - N; k += 8) {
        v8f a = load8(s.gx + k), b = load8(s.gy + k), g = load8(mg_ + k);
        sq += g * (a * a + b * b); cross += g * (a * load8(gx_ + k) + b * load8(gy_ + k)); sx += g * a; sy += g * b;
    }
    const float n = 1 / ng_, dx = rc.slopeX[0] * 4 / N, dy = rc.slopeY[0] * 4 / N;
    const float power = std::max(0.f, square(rc.gain) * sum8(sq) * n + 2 * rc.gain * n * (dx * sum8(sx) + dy * sum8(sy)) + dx * dx + dy * dy);
    const float dot = rc.gain * sum8(cross) * n + dx * edgeX_ + dy * edgeY_;
    return dullness(y.var, s_.lively) + cutPenalty(x.s * x.s / ((float)im.w * im.h), s_.whole) +
           s_.colourWeight() * (y.error + CHROMA * chroma) + s_.lineWeight() * std::max(0.f, power - 2 * dot + edge_);
}

template <int N> bool Aligner<N>::step(const Image& im, const Xform& x, const Recolor& rc, const Samples& s, float (&d)[4]) const {
    const float m = x.mirror ? -1.f : 1.f, c = std::cos(x.theta), q = std::sin(x.theta), ra = std::sqrt(aspect_);
    // How the sampled luma reacts to moving the photo along its own axes, scaling and turning it.
    const float ka = rc.gain * N / (2 * ra), kb = rc.gain * N * ra / 2, kz = rc.gain * N / 4;
    v8f u0;
    for (int i = 0; i < 8; i++) u0[i] = (float)i * 2 / N;
    v8f sum[4] = {}, b[4] = {}, h[10] = {};
    for (int j = 1; j < N - 1; j++) {
        const float v = at(j, N);
        for (int i = 0; i < N; i += 8) {
            const int k = j * N + i;
            const v8f mask = load8(mg_ + k), gx = load8(s.gx + k) * mask, gy = load8(s.gy + k) * mask, u = u0 + at(i, N);
            const v8f r = (rc.gain * (load8(s.y + k) - rc.meanY) + rc.meanY + rc.shift[0] + rc.slopeX[0] * u + rc.slopeY[0] * v -
                           (load8(y_.centred + k) + y_.mean)) * mask;
            const v8f a = ka * gx, t = kb * gy;
            const v8f g[4] = {m * c * a - q * t, m * q * a + c * t, kz * (u * gx + v * gy), kz * m * (u * gy * aspect_ - v * gx / aspect_)};
            for (int i1 = 0, o = 0; i1 < 4; i1++) {
                sum[i1] += g[i1]; b[i1] += g[i1] * r;
                for (int i2 = i1; i2 < 4; i2++) h[o++] += g[i1] * g[i2];
            }
        }
    }
    float H[4][4], B[4], S[4];
    for (int i = 0; i < 4; i++) S[i] = sum8(sum[i]);
    for (int i = 0, o = 0; i < 4; i++) {
        B[i] = -sum8(b[i]) / ng_;
        for (int k = i; k < 4; k++) H[i][k] = H[k][i] = (sum8(h[o++]) - S[i] * S[k] / ng_) / ng_;
    }
    B[2] += cutPenalty(std::exp(-1.f), s_.whole) / s_.colourWeight();
    for (int i = 0; i < 4; i++) H[i][i] = H[i][i] * 1.05f + (i < 2 ? 200.f : 400.f);

    // Coordinates that are at their limit and want to go beyond stay fixed.
    float ex, ey;
    halfExtent(x.theta, aspect_, ex, ey);
    const float smax = std::min(im.w / 2.f / ex, im.h / 2.f / ey), tilt = (float)(s_.maxTilt * M_PI / 180), eps = 1e-3f;
    const bool low[4] = {x.cx <= ex * x.s * (1 + eps), x.cy <= ey * x.s * (1 + eps), x.s <= smax / s_.zoom * (1 + eps), x.theta <= -tilt + eps};
    const bool high[4] = {x.cx >= im.w - ex * x.s * (1 + eps), x.cy >= im.h - ey * x.s * (1 + eps), x.s >= smax * (1 - eps), x.theta >= tilt - eps};
    bool fixed[4] = {};
    for (int round = 0; round < 4; round++) {
        float A[4][5];
        for (int i = 0; i < 4; i++) {
            for (int k = 0; k < 4; k++) A[i][k] = fixed[i] || fixed[k] ? (float)(i == k) : H[i][k];
            A[i][4] = fixed[i] ? 0 : B[i];
        }
        for (int i = 0; i < 4; i++)  // positive definite: no pivoting needed
            for (int k = 0; k < 4; k++) {
                if (k == i) continue;
                float f = A[k][i] / A[i][i];
                for (int l = i; l < 5; l++) A[k][l] -= f * A[i][l];
            }
        bool changed = false;
        for (int i = 0; i < 4; i++) {
            d[i] = A[i][4] / A[i][i];
            if (!fixed[i] && ((low[i] && d[i] < 0) || (high[i] && d[i] > 0))) fixed[i] = changed = true;
        }
        if (!changed) break;
    }
    // Beyond this the linear model is meaningless.
    const float most[4] = {.15f, .15f, .15f, .12f};
    float f = 1;
    for (int i = 0; i < 4; i++) f = std::min(f, most[i] / (std::fabs(d[i]) + 1e-9f));
    for (float& v : d) v *= f;
    return std::fabs(d[0]) + std::fabs(d[1]) + std::fabs(d[2]) + std::fabs(d[3]) > .002f;
}

template <int N> void Aligner<N>::refine(const Image& im, Candidate& c, int steps) const {
    Samples buffer[2];
    int now = 0;
    clampPlacement(c.xf, im.w, im.h, aspect_, s_.zoom);
    c.cost = judge(im, c.xf, c.rc, buffer[now]);
    const float tilt = (float)(s_.maxTilt * M_PI / 180);
    float d[4], part = 1;
    for (bool fresh = true; steps > 0; steps--) {
        if (fresh && !step(im, c.xf, c.rc, buffer[now], d)) break;
        Xform x = c.xf;
        x.cx += part * d[0] * x.s; x.cy += part * d[1] * x.s; x.s *= 1 + part * d[2];
        x.theta = std::clamp(x.theta + part * d[3], -tilt, tilt);
        clampPlacement(x, im.w, im.h, aspect_, s_.zoom);
        Recolor rc;
        float v = judge(im, x, rc, buffer[!now]);
        if (v < c.cost) {
            bool done = c.cost - v < .003f * c.cost;
            c.cost = v; c.xf = x; c.rc = rc; now = !now; fresh = true; part = 1;
            if (done) break;
        } else if (part < 1) break;
        else { part = .35f; fresh = false; }
    }
}

template class Aligner<16>;
template class Aligner<32>;

}  // namespace mosaic
