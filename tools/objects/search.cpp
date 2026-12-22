// Prototype of the object mosaic: search OBJECTS TARGET OUT.txt [key=value ..], called by objects.py.
// 1. Superpixels are merged pairwise into a tree of segments.
// 2. For every segment of the tree, the objects that fit best in shape and colour are found.
// 3. The cut through the tree with the least total error for the wanted number of objects is chosen.
// 4. The objects are placed, large ones on top.
// 5. Gaps are filled from below.
// 6. Small objects go on top where the picture is still wrong.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <queue>
#include <random>
#include <string>
#include <thread>
#include <vector>
using std::vector;
typedef float v8 __attribute__((vector_size(32)));
static inline v8 ld(const float *p) {
    v8 r;
    memcpy(&r, p, 32);
    return r;
}
static inline float sum(v8 a) {
    float t[8];
    memcpy(t, &a, 32);
    return t[0] + t[1] + t[2] + t[3] + t[4] + t[5] + t[6] + t[7];
}
static double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static std::map<std::string, float> K = {{"count", 140}, {"turn", 180}, {"recolour", .5}, {"hole", 700}, {"hide", 350},
    {"amin", .0006}, {"amax", .06}, {"threads", 4}, {"keep", 16}, {"fill", 1}, {"detail", 40}, {"gain", 250},
    {"shape", .6}, {"sp", 1500}, {"uses", 1}, {"up", 2.5}, {"z", 2.5}, {"shiftcost", .15}, {"seed", 1},
    {"fillmin", .0004}, {"scales", 3}, {"bound", 1}, {"focus", 1}, {"slack", 100}, {"spill", 600}};
static void parallel(int n, const std::function<void(int)> &f) {
    std::atomic<int> i{0};
    vector<std::thread> t;
    const int k = (int)K["threads"];
    auto run = [&] {
        for (int j; (j = i++) < n;) f(j);
    };
    for (int a = 1; a < k; a++) t.emplace_back(run);
    run();
    for (auto &a : t) a.join();
}
constexpr int N = 64;
constexpr float SIDE = 2.6f;
struct Object {
    float id, cx, cy, side, area;
    float mean[3], size8;
};
static vector<Object> O;
static vector<uint8_t> OM;
static vector<float> OL;           // mask, Lab at 64 x 64
static vector<float> C8, C16, C32; // premultiplied: m, L, a, b, |Lab|^2 per level
static vector<float> &level(int n) { return n == 8 ? C8 : n == 16 ? C16 : C32; }
static void lab(const uint8_t *p, float *o) {
    static float lin[256];
    static bool ok = [] {
        for (int i = 0; i < 256; i++) {
            float c = i / 255.f;
            lin[i] = c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f);
        }
        return true;
    }();
    (void)ok;
    float r = lin[p[0]], g = lin[p[1]], b = lin[p[2]], x = (.4124564f * r + .3575761f * g + .1804375f * b) / .95047f,
          y = .2126729f * r + .7151522f * g + .0721750f * b,
          z = (.0193339f * r + .1191920f * g + .9503041f * b) / 1.08883f;
    auto f = [](float t) { return t > .008856f ? std::cbrt(t) : 7.787f * t + 16.f / 116; };
    x = f(x);
    y = f(y);
    z = f(z);
    o[0] = 116 * y - 16;
    o[1] = 500 * (x - y);
    o[2] = 200 * (y - z);
}
struct Map {
    int w, h;
    vector<float> c[3];
};
static vector<Map> mip;
static int W, H;
static vector<float> freeMap;
static vector<int> rankOf;
static vector<uint8_t> partOf;
static vector<float> pic; // pic: 3 floats per pixel, unsmoothed
static inline void bil(const Map &m, float x, float y, float *o) {
    x = std::min(std::max(x - .5f, 0.f), m.w - 1.001f);
    y = std::min(std::max(y - .5f, 0.f), m.h - 1.001f);
    int i = (int)x, j = (int)y;
    float u = x - i, v = y - j;
    int q = j * m.w + i;
    float a = (1 - u) * (1 - v), b = u * (1 - v), c = (1 - u) * v, d = u * v;
    for (int k = 0; k < 3; k++) {
        const float *p = &m.c[k][q];
        o[k] = a * p[0] + b * p[1] + c * p[m.w] + d * p[m.w + 1];
    }
}
struct Place {
    float x, y, side, ang;
    int mir;
};
struct Region {
    int a = 0, b = 0;
    const uint8_t *own = nullptr;
    float area = 0, x = 0, y = 0;
    int part = 0;
}; // either a range of ranks or a mask
static inline bool in(const Region &r, int q) { return r.own ? r.own[q] : rankOf[q] >= r.a && rankOf[q] < r.b; }
static float up(int o, float side) { return side * K["z"] / O[o].side; }
struct Score {
    float cost;
    float shift[3];
    float seen;
};
// Error of object o at place p for region r in Lab^2 times pixels. free: only what is still visible counts.
static Score judge(int o, const Place &p, int n, const Region &r, bool useFree, const vector<float> *old = nullptr) {
    const float *c = &level(n)[(size_t)o * n * n * 5];
    const float cell = p.side / n, ca = std::cos(p.ang), sa = std::sin(p.ang), mi = p.mir ? -1.f : 1.f;
    int lv = 0;
    for (float t = cell; t > 1.5f && lv + 1 < (int)mip.size(); t /= 2) lv++;
    const Map &m = mip[lv];
    const float s = 1.f / (1 << lv);
    double e = 0, vis = 0, all = 0, cov = 0, was = 0, out = 0, d[3] = {};
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++, c += 5) {
            if (c[0] < .02f) continue;
            const float u = ((i + .5f) / n - .5f) * p.side * mi, v = ((j + .5f) / n - .5f) * p.side,
                        x = p.x + ca * u - sa * v, y = p.y + sa * u + ca * v;
            all += c[0];
            if (x < 0 || y < 0 || x >= W || y >= H) continue;
            const int q = (int)y * W + (int)x;
            const float f = useFree ? freeMap[q] : 1;
            if (in(r, q)) cov += c[0] * f;
            if (f <= 0) continue;
            if (partOf[q] != r.part) out += c[0];
            float t[3];
            bil(m, x * s, y * s, t);
            vis += c[0];
            e += c[4] + c[0] * (t[0] * t[0] + t[1] * t[1] + t[2] * t[2]) -
                 2 * (c[1] * t[0] + c[2] * t[1] + c[3] * t[2]);
            for (int k = 0; k < 3; k++) d[k] += c[0] * t[k] - c[1 + k];
            if (old) was += c[0] * (*old)[q];
        }
    const float a = cell * cell, rc = K["recolour"];
    Score z;
    z.seen = vis / std::max(all, 1e-6);
    float g = 0, sh = 0;
    for (int k = 0; k < 3; k++) {
        const float mean = d[k] / std::max(vis, 1e-6);
        z.shift[k] = mean * rc;
        g += mean * mean;
        sh += z.shift[k] * z.shift[k];
    }
    e -= g * vis * (1 - (1 - rc) * (1 - rc));
    e += K["shiftcost"] * sh * vis;
    z.cost = a * (e + K["hide"] * (all - vis) + K["spill"] * out) + (old ? -a * was : K["hole"] * (r.area - a * cov));
    return z;
}
struct Cand {
    int o;
    Place p;
    float cost;
};
static vector<int> used;
static vector<float> A8, A4; // objects at 8 x 8, one array per channel for the fast pass
static vector<float> angles() {
    vector<float> a;
    const float t = K["turn"];
    if (t >= 179)
        for (int i = 0; i < 12; i++) a.push_back(i * M_PI / 6);
    else {
        a = {0};
        for (float s = 15; s <= t + .1f; s += 15) {
            a.push_back(s * M_PI / 180);
            a.push_back(-s * M_PI / 180);
        }
    }
    return a;
}
static std::atomic<long long> looks{0}, glances{0};
// Objects at all turns and sizes against one region, on 8 x 8 samples. Those of similar colour come first;
// it stops as soon as the colour difference alone costs more than the objects found so far.
static vector<Cand> scan(const Region &r, bool useFree, int keep, const float *mean) {
    constexpr int M = 64, BLOCK = 128;
    const int n = (int)O.size();
    static const vector<float> ang = angles();
    const float rc = K["recolour"], cut = 1 - (1 - rc) * (1 - rc) - K["shiftcost"] * rc * rc, HO = K["hole"],
                HI = K["hide"], SP = K["spill"], UP = K["up"], Z = K["z"],
                least = SIDE * std::sqrt(r.area * .8f) * Z / UP;
    const int US = (int)K["uses"];
    static const float sc[5] = {1.05f, .8f, 1.38f, .6f, 1.8f};
    const int ns = (int)K["scales"];
    struct Win {
        Place p;
        float a;
        alignas(32) float F[M], T[3][M], Q[M], f[16], t[3][16], q[16];
    };
    vector<Win> win(ns * ang.size() * 2);
    size_t wi = 0;
    for (int si = 0; si < ns; si++)
        for (float an : ang)
            for (int mi = 0; mi < 2; mi++) {
                Win &w = win[wi++];
                w.p = {r.x, r.y, SIDE * std::sqrt(r.area * sc[si]), an, mi};
                const Place &p = w.p;
                const float cell = p.side / 8, ca = std::cos(an), sa = std::sin(an), mm = mi ? -1.f : 1.f;
                int lv = 0;
                for (float t = cell; t > 1.5f && lv + 1 < (int)mip.size(); t /= 2) lv++;
                const float s = 1.f / (1 << lv);
                w.a = cell * cell;
                for (int j = 0, k = 0; j < 8; j++)
                    for (int i = 0; i < 8; i++, k++) {
                        float f = 0, g = 0, h = 0;
                        for (int b = 0; b < 3; b++)
                            for (int a = 0; a < 3; a++) {
                                const float u = ((i + (a + .5f) / 3) / 8 - .5f) * p.side * mm,
                                            v = ((j + (b + .5f) / 3) / 8 - .5f) * p.side, x = p.x + ca * u - sa * v,
                                            y = p.y + sa * u + ca * v;
                                if (x < 0 || y < 0 || x >= W || y >= H) continue;
                                const int q = (int)y * W + (int)x;
                                const float fr = useFree ? freeMap[q] : 1;
                                f += fr;
                                if (in(r, q)) g += fr;
                                if (partOf[q] != r.part) h += fr;
                            }
                        f /= 9;
                        g /= 9;
                        const float u = ((i + .5f) / 8 - .5f) * p.side * mm, v = ((j + .5f) / 8 - .5f) * p.side;
                        float t[3];
                        bil(mip[lv], (p.x + ca * u - sa * v) * s, (p.y + sa * u + ca * v) * s, t);
                        w.F[k] = f;
                        w.Q[k] = f * (t[0] * t[0] + t[1] * t[1] + t[2] * t[2]) - HO * g + HI * (1 - f) + SP * h / 9;
                        for (int c = 0; c < 3; c++) w.T[c][k] = f * t[c];
                    }
                auto half = [](const float *a, float *b) {
                    for (int y = 0; y < 4; y++)
                        for (int x = 0; x < 4; x++)
                            b[y * 4 + x] = (a[y * 16 + x * 2] + a[y * 16 + x * 2 + 1] + a[y * 16 + x * 2 + 8] +
                                               a[y * 16 + x * 2 + 9]) /
                                           4;
                };
                half(w.F, w.f);
                half(w.Q, w.q);
                for (int c = 0; c < 3; c++) half(w.T[c], w.t[c]);
            }
    vector<std::pair<float, int>> id;
    id.reserve(n);
    for (int o = 0; o < n; o++)
        if (used[o] < US && O[o].side >= least) {
            float d = 0;
            for (int c = 0; c < 3; c++) d += (O[o].mean[c] - mean[c]) * (O[o].mean[c] - mean[c]);
            id.push_back({d, o});
        }
    vector<Cand> top;
    float thr = 1e30f;
    long long did = 0, few = 0;
    const float SLACK = K["slack"];
    auto less = [](const Cand &a, const Cand &b) { return a.cost < b.cost; };
    size_t from = 0;
    while (from < id.size()) {
        const size_t to = std::min(id.size(), from + BLOCK);
        std::nth_element(id.begin() + from, id.begin() + to - 1, id.end());
        float near = 1e30f;
        for (size_t i = from; i < to; i++) near = std::min(near, id[i].first);
        if (from && (1 - cut) * near * K["bound"] * r.area > thr) break;
        for (size_t i = from; i < to; i++) {
            const int o = id[i].second;
            const float *c = &A8[(size_t)o * M * 5], *g = &A4[(size_t)o * 80];
            Cand b{o, {}, 1e30f};
            for (const Win &w : win) {
                if (w.p.side * Z > UP * O[o].side) continue;
                v8 e{}, vi{}, d0{}, d1{}, d2{};
                if (thr < 1e29f) { // a rough look on 4 x 4 samples first
                    for (int k = 0; k < 16; k += 8) {
                        const v8 m = ld(g + k), l = ld(g + 16 + k), x = ld(g + 32 + k), y = ld(g + 48 + k),
                                 q = ld(g + 64 + k), f = ld(w.f + k), t0 = ld(w.t[0] + k), t1 = ld(w.t[1] + k),
                                 t2 = ld(w.t[2] + k);
                        e += q * f + m * ld(w.q + k) - 2 * (l * t0 + x * t1 + y * t2);
                        vi += m * f;
                        d0 += m * t0 - l * f;
                        d1 += m * t1 - x * f;
                        d2 += m * t2 - y * f;
                    }
                    const float v = sum(vi) + 1e-3f, x = sum(d0), y = sum(d1), z = sum(d2),
                                rough = 4 * w.a * (sum(e) - cut * (x * x + y * y + z * z) / v) + HO * r.area;
                    few++;
                    if (rough > thr + SLACK * r.area) continue;
                    e = vi = d0 = d1 = d2 = v8{};
                }
                for (int k = 0; k < M; k += 8) {
                    const v8 m = ld(c + k), l = ld(c + M + k), x = ld(c + 2 * M + k), y = ld(c + 3 * M + k),
                             q = ld(c + 4 * M + k), f = ld(w.F + k), t0 = ld(w.T[0] + k), t1 = ld(w.T[1] + k),
                             t2 = ld(w.T[2] + k);
                    e += q * f + m * ld(w.Q + k) - 2 * (l * t0 + x * t1 + y * t2);
                    vi += m * f;
                    d0 += m * t0 - l * f;
                    d1 += m * t1 - x * f;
                    d2 += m * t2 - y * f;
                }
                const float v = sum(vi) + 1e-3f, x = sum(d0), y = sum(d1), z = sum(d2),
                            cost = w.a * (sum(e) - cut * (x * x + y * y + z * z) / v) + HO * r.area;
                if (cost < b.cost) {
                    b.cost = cost;
                    b.p = w.p;
                }
                did++;
            }
            if (b.cost < thr) {
                top.push_back(b);
                std::push_heap(top.begin(), top.end(), less);
                if ((int)top.size() > keep) {
                    std::pop_heap(top.begin(), top.end(), less);
                    top.pop_back();
                }
                if ((int)top.size() == keep) thr = top[0].cost;
            }
        }
        from = to;
    }
    looks += did;
    glances += few;
    std::sort(top.begin(), top.end(), less);
    return top;
}
static void refine(Cand &c, const Region &r, bool useFree, const vector<float> *old = nullptr) {
    std::mt19937 g(c.o * 31 + 7);
    std::normal_distribution<float> d;
    const float lim = K["turn"] * M_PI / 180;
    c.cost = judge(c.o, c.p, 16, r, useFree, old).cost;
    for (int s = 0; s < 4; s++) {
        const float st[4] = {1, .5f, .25f, .12f};
        const int n = s < 2 ? 16 : 32;
        if (s == 2) c.cost = judge(c.o, c.p, 32, r, useFree, old).cost;
        for (int i = 0; i < 22; i++) {
            Place p = c.p;
            p.x += d(g) * p.side * .05f * st[s];
            p.y += d(g) * p.side * .05f * st[s];
            p.side *= std::exp(d(g) * .12f * st[s]);
            p.ang += d(g) * .22f * st[s];
            if (K["turn"] < 179) p.ang = std::min(std::max(p.ang, -lim), lim);
            if (up(c.o, p.side) > K["up"]) continue;
            const float v = judge(c.o, p, n, r, useFree, old).cost;
            if (v < c.cost) {
                c.cost = v;
                c.p = p;
            }
        }
    }
}
struct Placed {
    int o;
    Place p;
    float shift[3];
};
static vector<Placed> placed;
static vector<float> now3, err; // the mosaic so far (Lab) and its squared error
// Draws the object into the small copy of the mosaic. top: over everything, otherwise only where it is still free.
static void put(int o, const Place &p, const float *sh, bool top) {
    const int R = (int)(p.side * .75f) + 2, x0 = std::max(0, (int)p.x - R), x1 = std::min(W, (int)p.x + R),
              y0 = std::max(0, (int)p.y - R), y1 = std::min(H, (int)p.y + R);
    const float ca = std::cos(p.ang), sa = std::sin(p.ang), mi = p.mir ? -1.f : 1.f;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            const float dx = x + .5f - p.x, dy = y + .5f - p.y, u = (ca * dx + sa * dy) * mi / p.side + .5f,
                        v = (-sa * dx + ca * dy) / p.side + .5f;
            if (u < 0 || v < 0 || u >= 1 || v >= 1) continue;
            const int k = (int)(v * N) * N + (int)(u * N);
            if (OM[(size_t)o * N * N + k] < 128) continue;
            const int q = y * W + x;
            if (!top && freeMap[q] <= 0) continue;
            freeMap[q] = 0;
            const float *l = &OL[((size_t)o * N * N + k) * 3];
            float e = 0;
            for (int c = 0; c < 3; c++) {
                now3[q * 3 + c] = l[c] + sh[c];
                const float d = now3[q * 3 + c] - mip[0].c[c][q];
                e += d * d;
            }
            err[q] = e;
        }
}
int main(int argc, char **argv) {
    for (int i = 4; i < argc; i++) {
        char k[32];
        float v;
        if (sscanf(argv[i], "%31[^=]=%f", k, &v) == 2) {
            if (!K.count(k)) {
                printf("unknown %s\n", k);
                return 1;
            }
            K[k] = v;
        }
    }
    FILE *f = fopen(argv[1], "rb");
    int32_t n;
    if (!f || fread(&n, 4, 1, f) != 1) return 1;
    O.resize(n);
    OM.resize((size_t)n * N * N);
    vector<uint8_t> rgb((size_t)n * N * N * 3);
    OL.resize(rgb.size());
    for (int i = 0; i < n; i++)
        if (fread(&O[i], 4, 5, f) != 5 || fread(&OM[(size_t)i * N * N], 1, N * N, f) != N * N ||
            fread(&rgb[(size_t)i * N * N * 3], 1, N * N * 3, f) != N * N * 3)
            return 1;
    fclose(f);
    for (int l : {8, 16, 32}) level(l).resize((size_t)n * l * l * 5);
    A8.resize((size_t)n * 64 * 5);
    A4.resize((size_t)n * 80);
    parallel(n, [&](int i) {
        for (int k = 0; k < N * N; k++) lab(&rgb[((size_t)i * N * N + k) * 3], &OL[((size_t)i * N * N + k) * 3]);
        for (int l : {8, 16, 32}) {
            const int b = N / l;
            float *o = &level(l)[(size_t)i * l * l * 5];
            for (int y = 0; y < l; y++)
                for (int x = 0; x < l; x++, o += 5) {
                    float s[5] = {};
                    for (int v = 0; v < b; v++)
                        for (int u = 0; u < b; u++) {
                            const size_t k = (size_t)i * N * N + (y * b + v) * N + x * b + u;
                            const float m = OM[k] / 255.f;
                            const float *p = &OL[k * 3];
                            s[0] += m;
                            for (int c = 0; c < 3; c++) s[1 + c] += m * p[c];
                            s[4] += m * (p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
                        }
                    for (int c = 0; c < 5; c++) {
                        o[c] = s[c] / (b * b);
                        if (l == 8) {
                            A8[(size_t)i * 320 + c * 64 + y * 8 + x] = o[c];
                            A4[(size_t)i * 80 + c * 16 + y / 2 * 4 + x / 2] += o[c] / 4;
                        }
                    }
                }
        }
    });
    for (int i = 0; i < n; i++) {
        double s[4] = {};
        for (int k = 0; k < 64; k++)
            for (int c = 0; c < 4; c++) s[c] += A8[(size_t)i * 320 + c * 64 + k];
        for (int c = 0; c < 3; c++) O[i].mean[c] = s[1 + c] / std::max(s[0], 1e-6);
    }
    f = fopen(argv[2], "rb");
    int32_t d[2];
    if (!f || fread(d, 4, 2, f) != 2) return 1;
    W = d[0];
    H = d[1];
    vector<uint8_t> px(W * H * 3), sm(W * H * 3), mk(W * H);
    if (fread(px.data(), 1, px.size(), f) != px.size() || fread(sm.data(), 1, sm.size(), f) != sm.size() ||
        fread(mk.data(), 1, mk.size(), f) != mk.size())
        return 1;
    fclose(f);
    used.assign(n, 0);
    const double t0 = now();
    const int P = W * H;
    vector<float> S3(P * 3);
    mip.resize(1);
    mip[0].w = W;
    mip[0].h = H;
    for (auto &c : mip[0].c) c.resize(P);
    for (int q = 0; q < P; q++) {
        float t[3];
        lab(&px[q * 3], t);
        for (int c = 0; c < 3; c++) mip[0].c[c][q] = t[c];
        lab(&sm[q * 3], &S3[q * 3]);
    }
    while (mip.back().w > 24 && mip.back().h > 24) {
        const Map &a = mip.back();
        Map b;
        b.w = a.w / 2;
        b.h = a.h / 2;
        for (int c = 0; c < 3; c++) {
            b.c[c].resize(b.w * b.h);
            for (int y = 0; y < b.h; y++)
                for (int x = 0; x < b.w; x++) {
                    const float *p = &a.c[c][y * 2 * a.w + x * 2];
                    b.c[c][y * b.w + x] = (p[0] + p[1] + p[a.w] + p[a.w + 1]) / 4;
                }
        }
        mip.push_back(std::move(b));
    }
    // Superpixels (SLIC) on the smoothed picture; pixels of different marks never share one.
    const float step = std::sqrt(P / K["sp"]);
    const int gx = std::max(1, (int)std::round(W / step)), gy = std::max(1, (int)std::round(H / step));
    int ns = gx * gy;
    vector<float> ce(ns * 5);
    vector<int> lb(P, 0);
    vector<float> ds(P);
    for (int j = 0; j < gy; j++)
        for (int i = 0; i < gx; i++) {
            const int x = (i + .5f) * W / gx, y = (j + .5f) * H / gy, k = j * gx + i;
            ce[k * 5] = x;
            ce[k * 5 + 1] = y;
            for (int c = 0; c < 3; c++) ce[k * 5 + 2 + c] = S3[(y * W + x) * 3 + c];
        }
    for (int it = 0; it < 7; it++) {
        std::fill(ds.begin(), ds.end(), 1e30f);
        const float co = 8 * 8 / (step * step);
        for (int k = 0; k < ns; k++) {
            const float *c = &ce[k * 5];
            for (int y = std::max(0, (int)(c[1] - step * 1.2f)); y < std::min(H, (int)(c[1] + step * 1.2f) + 1); y++)
                for (int x = std::max(0, (int)(c[0] - step * 1.2f)); x < std::min(W, (int)(c[0] + step * 1.2f) + 1);
                     x++) {
                    const int q = y * W + x;
                    const float *s = &S3[q * 3];
                    const float v = (s[0] - c[2]) * (s[0] - c[2]) + (s[1] - c[3]) * (s[1] - c[3]) +
                                    (s[2] - c[4]) * (s[2] - c[4]) +
                                    co * ((x - c[0]) * (x - c[0]) + (y - c[1]) * (y - c[1]));
                    if (v < ds[q]) {
                        ds[q] = v;
                        lb[q] = k;
                    }
                }
        }
        vector<double> a(ns * 6, 0);
        for (int q = 0; q < P; q++) {
            double *s = &a[lb[q] * 6];
            s[0]++;
            s[1] += q % W;
            s[2] += q / W;
            for (int c = 0; c < 3; c++) s[3 + c] += S3[q * 3 + c];
        }
        for (int k = 0; k < ns; k++)
            if (a[k * 6] > 0)
                for (int c = 0; c < 5; c++) ce[k * 5 + c] = a[k * 6 + 1 + c] / a[k * 6];
    }
    // connected pieces; crumbs join a neighbour
    vector<int> cc(P, -1);
    vector<vector<int>> pc;
    for (int q = 0; q < P; q++)
        if (cc[q] < 0) {
            const int id = pc.size();
            pc.push_back({q});
            cc[q] = id;
            int prev = q % W ? cc[q - 1] : q >= W ? cc[q - W] : -1;
            auto &v = pc.back();
            for (size_t i = 0; i < v.size(); i++) {
                const int p = v[i], x = p % W;
                for (int t : {x ? p - 1 : -1, x + 1 < W ? p + 1 : -1, p - W, p + W < P ? p + W : -1})
                    if (t >= 0 && cc[t] < 0 && lb[t] == lb[q] && mk[t] == mk[q]) {
                        cc[t] = id;
                        v.push_back(t);
                    }
            }
            if (v.size() < step * step / 5 && prev >= 0 && prev != id && mk[pc[prev][0]] == mk[q]) {
                for (int p : v) {
                    cc[p] = prev;
                    pc[prev].push_back(p);
                }
                v.clear();
            }
        }
    vector<int> name(pc.size(), -1);
    ns = 0;
    for (size_t i = 0; i < pc.size(); i++)
        if (!pc[i].empty()) name[i] = ns++;
    for (int q = 0; q < P; q++) lb[q] = name[cc[q]];
    struct Node {
        double n = 0, x = 0, y = 0, c[3] = {}, per = 0;
        int l = -1, r = -1, a = 0, b = 0, part = 0;
        std::map<int, double> nb;
        bool alive = true;
        float cost = 0;
        vector<Cand> best;
    };
    vector<Node> T(ns);
    for (int q = 0; q < P; q++) {
        Node &t = T[lb[q]];
        t.n++;
        t.x += q % W + .5;
        t.y += q / W + .5;
        for (int c = 0; c < 3; c++) t.c[c] += S3[q * 3 + c];
        t.part = mk[q];
        for (int k = 0; k < 2; k++) {
            if (k ? q + W >= P : (q + 1) % W == 0) continue;
            const int o = lb[k ? q + W : q + 1];
            if (o != lb[q]) {
                t.nb[o]++;
                T[o].nb[lb[q]]++;
                t.per++;
                T[o].per++;
            }
        }
    }
    struct Link {
        double v;
        int a, b;
        bool operator<(const Link &o) const { return v > o.v; }
    };
    std::priority_queue<Link> Q;
    const double most = K["amax"] * P, shp = K["shape"];
    auto push = [&](int a, int b) {
        const Node &x = T[a], &y = T[b];
        if (x.part != y.part || x.n + y.n > most * 1.0001) return;
        double v = 0;
        for (int c = 0; c < 3; c++) {
            const double e = x.c[c] / x.n - y.c[c] / y.n;
            v += e * e;
        }
        v = (v + 6) * x.n * y.n / (x.n + y.n);
        const double sh = x.nb.at(b), pe = x.per + y.per - 2 * sh, k = pe * pe / (4 * M_PI * (x.n + y.n));
        v *= std::pow(std::max(1., k), shp);
        Q.push({v, a, b});
    };
    for (int i = 0; i < ns; i++)
        for (auto &e : T[i].nb)
            if (i < e.first) push(i, e.first);
    while (!Q.empty()) {
        const Link l = Q.top();
        Q.pop();
        if (!T[l.a].alive || !T[l.b].alive) continue;
        const int k = T.size();
        T.emplace_back();
        Node &z = T[k], &a = T[l.a], &b = T[l.b];
        a.alive = b.alive = false;
        z.l = l.a;
        z.r = l.b;
        z.part = a.part;
        z.n = a.n + b.n;
        z.x = a.x + b.x;
        z.y = a.y + b.y;
        for (int c = 0; c < 3; c++) z.c[c] = a.c[c] + b.c[c];
        z.per = a.per + b.per - 2 * a.nb[l.b];
        z.nb = a.nb;
        for (auto &e : b.nb) z.nb[e.first] += e.second;
        z.nb.erase(l.a);
        z.nb.erase(l.b);
        for (auto &e : z.nb) {
            auto &o = T[e.first].nb;
            o.erase(l.a);
            o.erase(l.b);
            o[k] = e.second;
        }
        for (auto &e : z.nb) push(k, e.first);
    }
    vector<int> rk(ns);
    int cnt = 0;
    std::function<void(int)> walk = [&](int k) {
        Node &t = T[k];
        t.a = cnt;
        if (t.l < 0)
            rk[k] = cnt++;
        else {
            walk(t.l);
            walk(t.r);
        }
        t.b = cnt;
    };
    vector<int> roots;
    for (int k = 0; k < (int)T.size(); k++)
        if (T[k].alive) {
            roots.push_back(k);
            walk(k);
        }
    partOf = mk;
    rankOf.resize(P);
    for (int q = 0; q < P; q++) rankOf[q] = rk[lb[q]];
    freeMap.assign(P, 1);
    now3.assign(P * 3, 0);
    err.assign(P, 0);
    const double t1 = now();
    vector<float> tone(cnt * 3, 0), many(cnt, 0);
    for (int q = 0; q < P; q++) {
        many[rankOf[q]]++;
        for (int c = 0; c < 3; c++) tone[rankOf[q] * 3 + c] += mip[0].c[c][q];
    }
    auto meanOf = [&](const Region &r) {
        std::array<float, 3> m{};
        float n = 0;
        if (r.own) {
            for (int q = 0; q < P; q++)
                if (r.own[q]) {
                    n++;
                    for (int c = 0; c < 3; c++) m[c] += mip[0].c[c][q];
                }
        } else
            for (int k = r.a; k < r.b; k++) {
                n += many[k];
                for (int c = 0; c < 3; c++) m[c] += tone[k * 3 + c];
            }
        for (auto &v : m) v /= n;
        return m;
    };
    auto seek = [&](const Region &r, bool useFree, int keep) { return scan(r, useFree, keep, meanOf(r).data()); };
    auto region = [&](int k) {
        const Node &t = T[k];
        Region r;
        r.a = t.a;
        r.b = t.b;
        r.area = t.n;
        r.x = t.x / t.n;
        r.y = t.y / t.n;
        r.part = t.part;
        return r;
    };
    vector<int> todo;
    for (int k = 0; k < (int)T.size(); k++)
        if (T[k].n >= K["amin"] * P) todo.push_back(k);
    std::sort(todo.begin(), todo.end(), [&](int a, int b) { return T[a].n > T[b].n; });
    parallel(todo.size(), [&](int i) {
        Node &t = T[todo[i]];
        t.best = seek(region(todo[i]), false, (int)K["keep"] * 2);
    });
    const double t2 = now();
    // the best cut: an own object for the segment, or its two halves separately
    vector<int> cut;
    float lam = 0, lo = 0, hi = 3e7f;
    vector<double> v(T.size());
    vector<char> split(T.size());
    for (int it = 0; it < 40; it++) {
        lam = it ? (lo + hi) / 2 : 0;
        for (int k = 0; k < (int)T.size(); k++) {
            const Node &t = T[k];
            const double im = t.part ? K["focus"] : 1;
            double own = t.best.empty() ? 1e18 : t.best[0].cost * im + lam,
                   two = t.l < 0 ? (t.best.empty() ? t.n * K["hole"] * .8 * im : 1e18) : v[t.l] + v[t.r];
            split[k] = two < own;
            v[k] = std::min(own, two);
        }
        cut.clear();
        std::function<void(int)> pick = [&](int k) {
            if (!split[k])
                cut.push_back(k);
            else if (T[k].l >= 0) {
                pick(T[k].l);
                pick(T[k].r);
            }
        };
        for (int r : roots) pick(r);
        if (!it && cut.size() <= K["count"]) break;
        if (cut.size() > K["count"])
            lo = lam;
        else
            hi = lam;
    }
    std::sort(cut.begin(), cut.end(), [&](int a, int b) { return T[a].n > T[b].n; });
    const double t3 = now();
    auto best = [&](vector<Cand> c, const Region &r, bool useFree, const vector<float> *old) {
        vector<Cand> u;
        for (auto &x : c)
            if (used[x.o] < K["uses"]) u.push_back(x);
        parallel(u.size(), [&](int i) { refine(u[i], r, useFree, old); });
        Cand b{-1, {}, 1e30f};
        for (auto &x : u)
            if (x.cost < b.cost) b = x;
        return b;
    };
    auto place = [&](const Cand &c, const Region &r, bool top) {
        const Score s = judge(c.o, c.p, 32, r, !top);
        used[c.o]++;
        Placed q{c.o, c.p, {s.shift[0], s.shift[1], s.shift[2]}};
        put(c.o, c.p, s.shift, top);
        if (top)
            placed.insert(placed.begin(), q);
        else
            placed.push_back(q);
    };
    for (int k : cut) {
        const Region r = region(k);
        auto c = T[k].best;
        int fresh = 0;
        for (auto &x : c) fresh += used[x.o] < K["uses"];
        if (fresh < K["keep"] / 2) c = seek(r, true, (int)K["keep"]);
        std::stable_sort(c.begin(), c.end(), [](const Cand &a, const Cand &b) { return a.cost < b.cost; });
        vector<Cand> u;
        for (auto &x : c)
            if (used[x.o] < K["uses"] && u.size() < K["keep"]) u.push_back(x);
        const Cand b = best(u, r, true, nullptr);
        if (b.o >= 0) place(b, r, false);
    }
    const size_t first = placed.size();
    const double t4 = now();
    auto open = [&] {
        double s = 0;
        for (float x : freeMap) s += x;
        return s / P;
    };
    const double gap1 = open();
    // gaps, from below
    vector<uint8_t> own(P);
    const float fm = K["fillmin"] * P;
    if (K["fill"] > 0)
        for (int round = 0; round < 6; round++) {
            vector<int> seen(P, 0);
            vector<vector<int>> gaps;
            for (int q = 0; q < P; q++)
                if (!seen[q] && freeMap[q] > 0) {
                    vector<int> v{q};
                    seen[q] = 1;
                    for (size_t i = 0; i < v.size(); i++) {
                        const int p = v[i], x = p % W;
                        for (int t : {x ? p - 1 : -1, x + 1 < W ? p + 1 : -1, p - W, p + W < P ? p + W : -1})
                            if (t >= 0 && !seen[t] && freeMap[t] > 0 && mk[t] == mk[q]) {
                                seen[t] = 1;
                                v.push_back(t);
                            }
                    }
                    if (v.size() >= fm) gaps.push_back(std::move(v));
                }
            std::sort(gaps.begin(), gaps.end(), [](auto &a, auto &b) { return a.size() > b.size(); });
            int done = 0;
            for (auto &g : gaps) { // the widest place of the gap, by repeated peeling
                std::fill(own.begin(), own.end(), 0);
                vector<int> cur;
                for (int q : g)
                    if (freeMap[q] > 0) {
                        own[q] = 1;
                        cur.push_back(q);
                    }
                if (cur.size() < fm) continue;
                vector<int> depth(P, 0), last = cur;
                int dep = 0;
                while (!last.empty()) {
                    dep++;
                    vector<int> nx;
                    for (int q : last) {
                        const int x = q % W;
                        if (x && x + 1 < W && q >= W && q + W < P && own[q - 1] == 1 && own[q + 1] == 1 &&
                            own[q - W] == 1 && own[q + W] == 1)
                            nx.push_back(q);
                        else
                            depth[q] = dep;
                    }
                    for (int q : last)
                        if (depth[q] == dep) own[q] = 2;
                    last = nx;
                }
                int c = cur[0];
                for (int q : cur)
                    if (depth[q] > depth[c]) c = q;
                const float R = 2.4f * depth[c] + 3;
                double sx = 0, sy = 0;
                int m = 0;
                for (int q : cur) {
                    const float dx = q % W - c % W, dy = q / W - c / W;
                    const bool y = dx * dx + dy * dy < R * R;
                    own[q] = y;
                    if (y) {
                        m++;
                        sx += q % W + .5;
                        sy += q / W + .5;
                    }
                }
                if (m < fm) continue;
                Region r;
                r.own = own.data();
                r.area = m;
                r.x = sx / m;
                r.y = sy / m;
                r.part = mk[c];
                const Cand b = best(seek(r, true, 10), r, true, nullptr);
                if (b.o >= 0) {
                    place(b, r, false);
                    done++;
                }
                for (int q : cur) own[q] = 0;
            }
            if (!done) break;
        }
    const size_t second = placed.size();
    const double t5 = now(), gap2 = open();
    for (int q = 0; q < P; q++)
        if (freeMap[q] > 0) err[q] = 150;
    // corrections on top
    int fix = 0;
    if (K["detail"] > 0) {
        struct Bad {
            double e;
            int k;
        };
        std::vector<char> gone(T.size(), 0);
        for (int round = 0; round < (int)K["detail"]; round++) {
            vector<double> s(cnt, 0);
            for (int q = 0; q < P; q++) s[rankOf[q]] += err[q];
            for (int i = 1; i < cnt; i++) s[i] += s[i - 1];
            vector<Bad> bad;
            for (int k = 0; k < (int)T.size(); k++) {
                const Node &t = T[k];
                if (gone[k] || t.n < K["amin"] * P * .5 || t.n > most / 4) continue;
                const double e = s[t.b - 1] - (t.a ? s[t.a - 1] : 0);
                if (e / t.n > K["gain"]) bad.push_back({(e / t.n - K["gain"]) * std::sqrt(t.n), k});
            }
            if (bad.empty()) break;
            std::sort(bad.begin(), bad.end(), [](const Bad &a, const Bad &b) { return a.e > b.e; });
            const int k = bad[0].k;
            gone[k] = 1;
            const Region r = region(k);
            auto c = T[k].best;
            if (c.empty()) c = seek(r, false, 12);
            if (c.size() > 12) c.resize(12);
            const Cand b = best(c, r, false, &err);
            if (b.o >= 0 && b.cost < -K["gain"] * r.area * .5) {
                place(b, r, true);
                fix++;
            }
        }
    }
    const double t6 = now();
    double e = 0;
    for (float x : err) e += x;
    FILE *g = fopen(argv[3], "w");
    for (auto &q : placed)
        fprintf(g, "%d %.3f %.3f %.3f %.5f %d %.3f %.3f %.3f\n", q.o, q.p.x, q.p.y, q.p.side, q.p.ang, q.p.mir,
            q.shift[0], q.shift[1], q.shift[2]);
    fclose(g);
    printf("%d objects in the database; %d superpixels, %zu segments searched, %zu chosen + %zu in gaps + %d on top; "
           "open %.1f%% -> %.1f%%; error %.1f\n",
        n, ns, todo.size(), first, second - first, fix, gap1 * 100, gap2 * 100, std::sqrt(e / P));
    printf("seconds: segments %.2f, search %.2f (%.0f million glances, %.0f million closer looks), cut %.2f, placing "
           "%.2f, gaps %.2f, on top %.2f, together %.2f\n",
        t1 - t0, t2 - t1, glances / 1e6, looks / 1e6, t3 - t2, t4 - t3, t5 - t4, t6 - t5, t6 - t0);
}
