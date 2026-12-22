#include "descriptor.h"

namespace mosaic {

namespace {

constexpr int MAX_LEN = 192;

// cosines(n)[x] holds the 8 lowest DCT basis functions of length n at sample x, scaled so that squared
// coefficients sum to the mean square of the samples.
struct Cosines {
    std::vector<v8f> data;
    int start[MAX_LEN + 1];
    Cosines() {
        int total = 0;
        for (int n = 1; n <= MAX_LEN; n++) { start[n] = total; total += n; }
        data.resize(total);
        for (int n = 1; n <= MAX_LEN; n++)
            for (int x = 0; x < n; x++)
                for (int u = 0; u < 8; u++)
                    data[start[n] + x][u] = u < n ? (float)((u ? std::sqrt(2.0) : 1.0) / n * std::cos(M_PI * (x + .5) * u / n)) : 0.f;
    }
};
const v8f* cosines(int n) {
    static const Cosines c;
    return &c.data[c.start[n]];
}

// Which coefficient ends up at which position of a code.
struct Order {
    uint8_t plane[AC], u[AC], v[AC];
    uint8_t from[AC];  // index into the 64 luma, 16 cb, 16 cr coefficients
    Order() {
        int n = 0;
        auto lowest = [&](int p, int size, int least, int count) {
            std::vector<std::pair<int, int>> a;
            for (int j = 0; j < size; j++) for (int i = 0; i < size; i++) if (i * i + j * j >= least) a.push_back({i, j});
            std::stable_sort(a.begin(), a.end(), [](auto& x, auto& y) {
                return x.first * x.first + x.second * x.second < y.first * y.first + y.second * y.second; });
            for (int k = 0; k < count; k++, n++) {
                plane[n] = (uint8_t)p; u[n] = (uint8_t)a[k].first; v[n] = (uint8_t)a[k].second;
                from[n] = (uint8_t)(p ? 48 + p * 16 + v[n] * 4 + u[n] : v[n] * 8 + u[n]);
            }
        };
        lowest(0, 8, 2, 40); lowest(1, 4, 1, 12); lowest(2, 4, 1, 12);
    }
};
const Order& order() { static const Order o; return o; }

}  // namespace

Coder::Coder(float colourWeight, float lineWeight, float slackC) {
    const Order& o = order();
    const float scale = 1.6f;
    perUnit = 1 / (scale * scale);
    // Follows the precise comparison in Aligner: slightly blurred brightness and its gradients on 16 x 16 samples.
    auto luma = [&](int u, int v) {
        auto blurred = [](int f) { return std::pow(std::cos((float)M_PI * f / 32), 4.f); };
        auto slope = [](int f) { float s = std::sin((float)M_PI * f / 16); return 4 * s * s; };
        return std::sqrt((colourWeight + lineWeight * (slope(u) + slope(v))) * blurred(u) * blurred(v));
    };
    slope = luma(1, 0) * luma(1, 0);
    for (int i = 0; i < AC; i++) weight[i] = scale * (o.plane[i] ? std::sqrt(CHROMA * colourWeight) : luma(o.u[i], o.v[i]));
    for (int i = 0; i < HALF; i++) {
        int k = i + HALF;
        slack[i] = o.plane[k] && o.u[k] + o.v[k] == 1 ? (uint8_t)std::min(255.f, weight[k] * RAMP * slackC) : 0;
    }
}

void Coder::encode(const v8f (&y)[8], const v4f (&cb)[4], const v4f (&cr)[4], Desc& d) const {
    float c[96];
    std::memcpy(c, y, 256); std::memcpy(c + 64, cb, 64); std::memcpy(c + 80, cr, 64);
    const Order& o = order();
    alignas(32) float raw[AC];
    for (int i = 0; i < AC; i++) raw[i] = c[o.from[i]];
    v8f energy{}, power{};
    for (int i = 0; i < AC; i += 8) {
        v8f r = load8(raw + i), v = r * load8(weight + i);
        if (i < 40) energy += r * r;
        // rounds to the nearest integer
        v8i q = __builtin_convertvector(min8(max8(v, splat8(-127)), splat8(127)) + 128.5f, v8i) - 128;
        v8b b = __builtin_convertvector(q, v8b);
        std::memcpy(d.code.ac + i, &b, 8);
        if (i < HALF) { v8f f = __builtin_convertvector(q, v8f); power += f * f; }
    }
    d.y = c[0]; d.cb = c[64]; d.cr = c[80]; d.sx = c[1]; d.sy = c[8];
    d.energy = sum8(energy) + d.sx * d.sx + d.sy * d.sy;
    d.power = sum8(power);
}

Code Coder::mirrored(const Code& c) {
    const Order& o = order();
    Code r;
    for (int i = 0; i < AC; i++) r.ac[i] = o.u[i] & 1 ? (int8_t)-c.ac[i] : c.ac[i];
    return r;
}

void Raster::resize(int width, int height) {
    w = width; h = height;
    y.resize((size_t)w * h);
    cb.resize((size_t)(w / 2) * (h / 2)); cr.resize(cb.size());
}

// Vector register use matters here: eight (four) independent sums keep the multiply-add units busy.
void Projector::rows(const Raster& r, int x0, int w, int y0, int y1) {
    first_ = y0;
    luma_.resize(y1 - y0);
    cb_.resize((y1 - y0) / 2); cr_.resize(cb_.size());
    const v8f* t = cosines(w);
    const size_t s = r.w;
    int y = y0;
    for (; y + 8 <= y1; y += 8) {
        const float* p = &r.y[y * s + x0];
        v8f a0{}, a1{}, a2{}, a3{}, a4{}, a5{}, a6{}, a7{};
        for (int x = 0; x < w; x++, p++) {
            v8f b = t[x];
            a0 += b * p[0]; a1 += b * p[s]; a2 += b * p[2 * s]; a3 += b * p[3 * s];
            a4 += b * p[4 * s]; a5 += b * p[5 * s]; a6 += b * p[6 * s]; a7 += b * p[7 * s];
        }
        v8f* o = &luma_[y - y0];
        o[0] = a0; o[1] = a1; o[2] = a2; o[3] = a3; o[4] = a4; o[5] = a5; o[6] = a6; o[7] = a7;
    }
    for (; y < y1; y += 2) {
        const float* p = &r.y[y * s + x0];
        v8f a0{}, a1{};
        for (int x = 0; x < w; x++, p++) { a0 += t[x] * p[0]; a1 += t[x] * p[s]; }
        luma_[y - y0] = a0; luma_[y - y0 + 1] = a1;
    }
    t = cosines(w / 2);
    const size_t cs = r.w / 2;
    auto low = [](v8f v) { v4f l; std::memcpy(&l, &v, 16); return l; };
    int cy = y0 / 2, ce = y1 / 2;
    for (; cy + 4 <= ce; cy += 4) {
        const float *p = &r.cb[cy * cs + x0 / 2], *q = &r.cr[cy * cs + x0 / 2];
        v4f a0{}, a1{}, a2{}, a3{}, b0{}, b1{}, b2{}, b3{};
        for (int x = 0; x < w / 2; x++, p++, q++) {
            v4f b = low(t[x]);
            a0 += b * p[0]; a1 += b * p[cs]; a2 += b * p[2 * cs]; a3 += b * p[3 * cs];
            b0 += b * q[0]; b1 += b * q[cs]; b2 += b * q[2 * cs]; b3 += b * q[3 * cs];
        }
        v4f *o = &cb_[cy - y0 / 2], *z = &cr_[cy - y0 / 2];
        o[0] = a0; o[1] = a1; o[2] = a2; o[3] = a3; z[0] = b0; z[1] = b1; z[2] = b2; z[3] = b3;
    }
    for (; cy < ce; cy++) {
        const float *p = &r.cb[cy * cs + x0 / 2], *q = &r.cr[cy * cs + x0 / 2];
        v4f a{}, b{};
        for (int x = 0; x < w / 2; x++) { v4f k = low(t[x]); a += k * p[x]; b += k * q[x]; }
        cb_[cy - y0 / 2] = a; cr_[cy - y0 / 2] = b;
    }
}

void Projector::describe(int y, int h, const Coder& c, Desc& d) const {
    const v8f* p = &luma_[y - first_];
    const v8f* t = cosines(h);
    v8f a[8] = {};
    for (int i = 0; i < h; i++) for (int v = 0; v < 8; v++) a[v] += p[i] * t[i][v];
    const v4f *q = &cb_[(y - first_) / 2], *r = &cr_[(y - first_) / 2];
    t = cosines(h / 2);
    v4f b[4] = {}, e[4] = {};
    for (int i = 0; i < h / 2; i++) for (int v = 0; v < 4; v++) { b[v] += q[i] * t[i][v]; e[v] += r[i] * t[i][v]; }
    c.encode(a, b, e, d);
}

}  // namespace mosaic
