// A small network runner: 3 x 3 filters (Winograd 4 x 4), pooling, enlarging, joining. Pictures are kept in blocks of 8
// channels.
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <vector>
namespace seg {
typedef float v8 __attribute__((vector_size(32)));
static inline v8 ld(const float *p) {
    v8 r;
    memcpy(&r, p, 32);
    return r;
}
static inline void st(float *p, v8 v) { memcpy(p, &v, 32); }
static inline v8 all(float x) { return v8{} + x; }
static inline v8 pos(v8 a) { return a > 0 ? a : v8{}; }
struct Tensor {
    int c = 0, h = 0, w = 0;
    std::vector<float> d;
    void size(int C, int H, int W) {
        c = C;
        h = H;
        w = W;
        d.resize((size_t)((C + 7) / 8) * H * W * 8);
    }
    int b() const { return (c + 7) / 8; }
    float *at(int k, int y, int x) { return &d[((size_t)k * h * w + (size_t)y * w + x) * 8]; }
    const float *at(int k, int y, int x) const { return const_cast<Tensor *>(this)->at(k, y, x); }
};
struct Op {
    int32_t type, out, a, b, cin, cout, k, dil, relu, at;
};
static float half(uint16_t h) {
    const uint32_t s = (h & 0x8000u) << 16, e = (h >> 10) & 31, m = h & 1023;
    uint32_t r;
    if (!e) {
        float f = m / 16777216.f;
        memcpy(&r, &f, 4);
        r |= s;
    } else
        r = s | ((e + 112) << 23) | (m << 13);
    float f;
    memcpy(&f, &r, 4);
    return f;
}
template <int V, int R>
static void kernel(const float *a, int ai, const float *w, float *b, int bi, int n) { // R tiles, V * 8 filters
    v8 s[R][V] = {};
    for (int k = 0; k < n; k++, w += V * 8)
        for (int r = 0; r < R; r++) {
            const v8 x = all(a[r * ai + k]);
            for (int v = 0; v < V; v++) s[r][v] += x * ld(w + v * 8);
        }
    for (int r = 0; r < R; r++)
        for (int v = 0; v < V; v++) st(b + r * bi + v * 8, s[r][v]);
}
class Net {
  public:
    std::vector<Op> ops;
    std::vector<float> weights;
    int tensors = 0, end = 0, threads = 1;
    std::vector<std::vector<float>> wino;
    bool load(const char *f) {
        FILE *h = fopen(f, "rb");
        int32_t n[4];
        if (!h || fread(n, 4, 4, h) != 4) return false;
        ops.resize(n[0]);
        tensors = n[1];
        end = n[2];
        std::vector<uint16_t> q(n[3]);
        if (fread(ops.data(), sizeof(Op), n[0], h) != (size_t)n[0] || fread(q.data(), 2, n[3], h) != (size_t)n[3])
            return false;
        fclose(h);
        weights.resize(n[3]);
        for (int i = 0; i < n[3]; i++) weights[i] = half(q[i]);
        wino.resize(ops.size());
        for (size_t i = 0; i < ops.size(); i++)
            if (!ops[i].type) prepare(ops[i], wino[i]);
        return true;
    }
    Tensor run(Tensor in) const {
        std::vector<Tensor> t(tensors);
        std::vector<int> last(tensors, 0);
        for (size_t i = 0; i < ops.size(); i++) {
            last[ops[i].a] = i;
            if (ops[i].b >= 0) last[ops[i].b] = i;
        }
        t[0] = std::move(in);
        for (size_t i = 0; i < ops.size(); i++) {
            const Op &o = ops[i];
            const Tensor &a = t[o.a];
            Tensor &r = t[o.out];
            if (o.type == 0) {
                r.size(o.cout, a.h, a.w);
                if (o.k == 3 && o.dil == 1)
                    conv(o, wino[i], a, r);
                else
                    plain(o, a, r);
            } else if (o.type == 1)
                pool(a, r);
            else if (o.type == 2)
                enlarge(a, r, t[o.b].h, t[o.b].w);
            else if (o.type == 3)
                join(a, t[o.b], r);
            else if (o.type == 4) {
                r = a;
                for (size_t k = 0; k < r.d.size(); k++) r.d[k] += t[o.b].d[k];
            } else {
                r = a;
                for (auto &x : r.d) x = 1 / (1 + std::exp(-x));
            }
            for (int k : {o.a, o.b})
                if (k >= 0 && last[k] == (int)i) std::vector<float>().swap(t[k].d);
        }
        return std::move(t[end]);
    }

  private:
    void parallel(int n, const std::function<void(int)> &f) const {
        std::atomic<int> i{0};
        auto go = [&] {
            for (int j; (j = i++) < n;) f(j);
        };
        std::vector<std::thread> t;
        for (int k = 1; k < threads; k++) t.emplace_back(go);
        go();
        for (auto &x : t) x.join();
    }
    void prepare(const Op &o, std::vector<float> &w) const {
        const float *k = &weights[o.at];
        const int ci = (o.cin + 7) / 8 * 8, co = (o.cout + 7) / 8 * 8, V = co >= 16 ? 16 : 8;
        if (o.k == 3 && o.dil == 1) {
            static const float G[6][3] = {{1 / 4.f, 0, 0}, {-1 / 6.f, -1 / 6.f, -1 / 6.f},
                {-1 / 6.f, 1 / 6.f, -1 / 6.f}, {1 / 24.f, 1 / 12.f, 1 / 6.f}, {1 / 24.f, -1 / 12.f, 1 / 6.f},
                {0, 0, 1}};
            w.assign((size_t)36 * ci * co, 0);
            for (int a = 0; a < o.cout; a++)
                for (int b = 0; b < o.cin; b++) {
                    const float *q = k + ((size_t)a * o.cin + b) * 9;
                    float t[6][3];
                    for (int i = 0; i < 6; i++)
                        for (int j = 0; j < 3; j++) t[i][j] = G[i][0] * q[j] + G[i][1] * q[3 + j] + G[i][2] * q[6 + j];
                    for (int i = 0; i < 6; i++)
                        for (int j = 0; j < 6; j++)
                            w[((size_t)(i * 6 + j) * co + a / V * V) * ci + b * V + a % V] = t[i][0] * G[j][0] +
                                                                                             t[i][1] * G[j][1] +
                                                                                             t[i][2] * G[j][2];
                }
        } else {
            const int s = o.k * o.k;
            w.assign((size_t)s * ci * co, 0);
            for (int a = 0; a < o.cout; a++)
                for (int b = 0; b < o.cin; b++)
                    for (int q = 0; q < s; q++)
                        w[((size_t)q * co + a / 8 * 8) * ci + b * 8 + a % 8] = k[((size_t)a * o.cin + b) * s + q];
        }
    }
    void conv(const Op &o, const std::vector<float> &W, const Tensor &a, Tensor &r) const {
        const int H = a.h, w = a.w, ty = (H + 3) / 4, tx = (w + 3) / 4, ci = a.b() * 8, co = r.b() * 8;
        const float *bias = &weights[o.at + (size_t)o.cin * o.cout * 9];
        constexpr int T = 24;
        parallel(ty, [&](int y0) {
            static thread_local std::vector<float> A, B;
            A.resize((size_t)36 * T * ci);
            B.resize((size_t)36 * T * co);
            for (int x0 = 0; x0 < tx; x0 += T) {
                const int n = std::min(T, tx - x0);
                for (int t = 0; t < n; t++)
                    for (int c = 0; c < ci / 8; c++) {
                        v8 d[6][6], e[6][6];
                        const int sx = (x0 + t) * 4 - 1, sy = y0 * 4 - 1;
                        for (int j = 0; j < 6; j++) {
                            const int y = sy + j;
                            if (y < 0 || y >= H) {
                                for (auto &v : d[j]) v = v8{};
                                continue;
                            }
                            const float *p = a.at(c, y, 0);
                            for (int i = 0; i < 6; i++) {
                                const int x = sx + i;
                                d[j][i] = x < 0 || x >= w ? v8{} : ld(p + x * 8);
                            }
                        }
                        auto f = [](const v8 &a, const v8 &b, const v8 &c, const v8 &d, const v8 &e, const v8 &f, v8 *o,
                                     int s) {
                            const v8 p = e - 4 * c, q = d - 4 * b, u = e - c, v = 2 * (d - b);
                            o[0] = 4 * a - 5 * c + e;
                            o[s] = p + q;
                            o[2 * s] = p - q;
                            o[3 * s] = u + v;
                            o[4 * s] = u - v;
                            o[5 * s] = 4 * b - 5 * d + f;
                        };
                        for (int i = 0; i < 6; i++)
                            f(d[0][i], d[1][i], d[2][i], d[3][i], d[4][i], d[5][i], &e[0][i], 6);
                        for (int j = 0; j < 6; j++) {
                            v8 g[6];
                            f(e[j][0], e[j][1], e[j][2], e[j][3], e[j][4], e[j][5], g, 1);
                            for (int i = 0; i < 6; i++) st(&A[((size_t)(j * 6 + i) * T + t) * ci + c * 8], g[i]);
                        }
                    }
                for (int f = 0; f < 36; f++) {
                    const float *p = &A[(size_t)f * T * ci];
                    float *q = &B[(size_t)f * T * co];
                    const float *k = &W[(size_t)f * co * ci];
                    if (co >= 16)
                        for (int c = 0; c < co; c += 16) {
                            int t = 0;
                            for (; t + 6 <= n; t += 6)
                                kernel<2, 6>(p + t * ci, ci, k + (size_t)c * ci, q + t * co + c, co, ci);
                            for (; t < n; t++) kernel<2, 1>(p + t * ci, ci, k + (size_t)c * ci, q + t * co + c, co, ci);
                        }
                    else
                        for (int t = 0; t < n; t++) kernel<1, 1>(p + t * ci, ci, k, q + t * co, co, ci);
                }
                for (int t = 0; t < n; t++)
                    for (int c = 0; c < co / 8; c++) {
                        v8 d[6][6], e[4][6];
                        for (int j = 0; j < 6; j++)
                            for (int i = 0; i < 6; i++) d[j][i] = ld(&B[((size_t)(j * 6 + i) * T + t) * co + c * 8]);
                        auto f = [](const v8 &a, const v8 &b, const v8 &c, const v8 &d, const v8 &e, const v8 &f, v8 *o,
                                     int s) {
                            const v8 p = b + c, q = b - c, u = d + e, v = d - e;
                            o[0] = a + p + u;
                            o[s] = q + 2 * v;
                            o[2 * s] = p + 4 * u;
                            o[3 * s] = q + 8 * v + f;
                        };
                        for (int i = 0; i < 6; i++)
                            f(d[0][i], d[1][i], d[2][i], d[3][i], d[4][i], d[5][i], &e[0][i], 6);
                        float z[8] = {};
                        for (int i = 0; i < 8 && c * 8 + i < o.cout; i++) z[i] = bias[c * 8 + i];
                        const v8 bi = ld(z);
                        for (int j = 0; j < 4 && y0 * 4 + j < H; j++) {
                            v8 g[4];
                            f(e[j][0], e[j][1], e[j][2], e[j][3], e[j][4], e[j][5], g, 1);
                            for (int i = 0; i < 4 && (x0 + t) * 4 + i < w; i++) {
                                v8 v = g[i] + bi;
                                if (o.relu) v = pos(v);
                                st(r.at(c, y0 * 4 + j, (x0 + t) * 4 + i), v);
                            }
                        }
                    }
            }
        });
    }
    void plain(const Op &o, const Tensor &a, Tensor &r) const {
        const std::vector<float> &W = wino[&o - ops.data()];
        const int s = o.k * o.k, ci = a.b() * 8, co = r.b() * 8, m = o.k / 2;
        const float *bias = &weights[o.at + (size_t)o.cin * o.cout * s];
        parallel(a.h, [&](int y) {
            for (int c = 0; c < co / 8; c++) {
                float z[8] = {};
                for (int i = 0; i < 8 && c * 8 + i < o.cout; i++) z[i] = bias[c * 8 + i];
                for (int x = 0; x < a.w; x++) {
                    v8 v = ld(z);
                    for (int q = 0; q < s; q++) {
                        const int yy = y + (q / o.k - m) * o.dil, xx = x + (q % o.k - m) * o.dil;
                        if (yy < 0 || xx < 0 || yy >= a.h || xx >= a.w) continue;
                        const float *w = &W[((size_t)q * co + c * 8) * ci];
                        for (int b = 0; b < ci / 8; b++) {
                            const float *p = a.at(b, yy, xx);
                            for (int k = 0; k < 8; k++) v += all(p[k]) * ld(w + (b * 8 + k) * 8);
                        }
                    }
                    if (o.relu) v = pos(v);
                    st(r.at(c, y, x), v);
                }
            }
        });
    }
    static void pool(const Tensor &a, Tensor &r) {
        r.size(a.c, (a.h + 1) / 2, (a.w + 1) / 2);
        for (int c = 0; c < a.b(); c++)
            for (int y = 0; y < r.h; y++)
                for (int x = 0; x < r.w; x++) {
                    v8 v = ld(a.at(c, 2 * y, 2 * x));
                    for (int k = 1; k < 4; k++) {
                        const int yy = 2 * y + k / 2, xx = 2 * x + k % 2;
                        if (yy >= a.h || xx >= a.w) continue;
                        const v8 q = ld(a.at(c, yy, xx));
                        v = q > v ? q : v;
                    }
                    st(r.at(c, y, x), v);
                }
    }
    static void enlarge(const Tensor &a, Tensor &r, int h, int w) {
        r.size(a.c, h, w);
        const float sy = (float)a.h / h, sx = (float)a.w / w;
        std::vector<int> i0(w), i1(w);
        std::vector<float> f(w);
        auto pos1 = [](int o, float s, int n, int &a, int &b, float &u) {
            float p = n > 1 || s != 1 ? (o + .5f) * s - .5f : 0;
            p = std::max(0.f, std::min(p, n - 1.f));
            a = (int)p;
            b = std::min(a + 1, n - 1);
            u = p - a;
        };
        for (int x = 0; x < w; x++) pos1(x, sx, a.w, i0[x], i1[x], f[x]);
        for (int c = 0; c < a.b(); c++)
            for (int y = 0; y < h; y++) {
                int j0, j1;
                float v;
                pos1(y, sy, a.h, j0, j1, v);
                const float *p = a.at(c, j0, 0), *q = a.at(c, j1, 0);
                for (int x = 0; x < w; x++) {
                    const v8 t = ld(p + i0[x] * 8) * (1 - f[x]) + ld(p + i1[x] * 8) * f[x],
                             b = ld(q + i0[x] * 8) * (1 - f[x]) + ld(q + i1[x] * 8) * f[x];
                    st(r.at(c, y, x), t * (1 - v) + b * v);
                }
            }
    }
    static void join(const Tensor &a, const Tensor &b, Tensor &r) {
        if (a.c % 8 == 0) {
            r.size(a.c + b.c, a.h, a.w);
            memcpy(r.d.data(), a.d.data(), a.d.size() * 4);
            memcpy(r.d.data() + a.d.size(), b.d.data(), b.d.size() * 4);
        } else {
            r.size(a.c + b.c, a.h, a.w);
            for (int c = 0; c < r.c; c++) {
                const Tensor &s = c < a.c ? a : b;
                const int k = c < a.c ? c : c - a.c;
                for (int i = 0; i < a.h * a.w; i++)
                    r.d[((size_t)(c / 8) * a.h * a.w + i) * 8 + c % 8] =
                        s.d[((size_t)(k / 8) * a.h * a.w + i) * 8 + k % 8];
            }
        }
    }
};
} // namespace seg
