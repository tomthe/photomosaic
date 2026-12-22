#include "descriptor.h"

namespace mosaic {

namespace {

constexpr int MAX_LEN = Projector::MAX_SIDE;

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
    std::fill_n(weight, 96, 0.f); std::fill_n(shown, 64, 0.f);
    shown[1] = shown[8] = 1;
    for (int i = 0; i < AC; i++) {
        weight[o.from[i]] = scale * (o.plane[i] ? std::sqrt(CHROMA * colourWeight) : luma(o.u[i], o.v[i]));
        if (!o.plane[i]) shown[o.from[i]] = 1;
    }
    for (int i = 0; i < HALF; i++) {
        int k = i + HALF;
        slack[i] = o.plane[k] && o.u[k] + o.v[k] == 1 ? (uint8_t)std::min(255.f, weight[o.from[k]] * RAMP * slackC) : 0;
    }
}

void Coder::encode(const v8f (&y)[8], const v4f (&cb)[4], const v4f (&cr)[4], Desc& d) const {
    alignas(32) int8_t all[96];
    auto quantise = [&](int at, v8f a, v8f b) {
        auto round = [](v8f v) {
            return (int64_t)__builtin_convertvector(__builtin_convertvector(min8(max8(v, splat8(-127)), splat8(127)) + 128.5f, v8i) - 128, v8b);
        };
        const int64_t both[2] = {round(a * load8(weight + at)), round(b * load8(weight + at + 8))};
        std::memcpy(all + at, both, 16);
    };
    v8f energy{};
    for (int v = 0; v < 8; v += 2) {
        quantise(8 * v, y[v], y[v + 1]);
        energy += y[v] * y[v] * load8(shown + 8 * v) + y[v + 1] * y[v + 1] * load8(shown + 8 * v + 8);
    }
    v8f c[4];
    std::memcpy(c, cb, 64); std::memcpy(c + 2, cr, 64);
    quantise(64, c[0], c[1]); quantise(80, c[2], c[3]);
    lookup64(all, order().from, d.code.ac);
    static const Code zero{};
    d.power = (float)distance32(d.code.ac, zero.ac);
    d.energy = sum8(energy);
    d.y = y[0][0]; d.cb = cb[0][0]; d.cr = cr[0][0]; d.sx = y[0][1]; d.sy = y[1][0];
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

// The even basis functions are symmetric, the odd ones antisymmetric, so rows can be taken in pairs.
template <int N, class V> static void transform(const V* p, int n, V (&a)[N]) {
    const v8f* t = cosines(n);
    for (V& v : a) v = V{};
    for (int i = 0; i < n / 2; i++) {
        const V even = p[i] + p[n - 1 - i], odd = p[i] - p[n - 1 - i];
        for (int v = 0; v < N; v += 2) { a[v] += even * t[i][v]; a[v + 1] += odd * t[i][v + 1]; }
    }
    if (n % 2) for (int v = 0; v < N; v += 2) a[v] += p[n / 2] * t[n / 2][v];
}

void Projector::describe(int y, int h, const Coder& c, Desc& d) const {
    v8f a[8];
    v4f b[4], e[4];
    transform(&luma_[y - first_], h, a);
    transform(&cb_[(y - first_) / 2], h / 2, b);
    transform(&cr_[(y - first_) / 2], h / 2, e);
    c.encode(a, b, e, d);
}

}  // namespace mosaic
