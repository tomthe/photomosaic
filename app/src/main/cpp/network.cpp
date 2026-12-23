#include <cmath>
#include <cstring>
#include "imaging.h"
#include "network.h"

namespace mosaic {

namespace {

float fromHalf(uint16_t h) {
    const int e = (h >> 10) & 31;
    const float m = (float)(h & 1023) / 1024, v = e ? std::ldexp(1 + m, e - 15) : std::ldexp(m, -14);
    return h & 0x8000 ? -v : v;
}

typedef Network::real real;
typedef Network::vec vec;

// Winograd's method: 36 multiplications instead of 144 for a 3 x 3 filter on a square of 4 x 4 pixels. Filters and
// pictures are seen as polynomials whose values at 0, P, -P, Q, -Q and infinity get multiplied. With 1 and 2, which are
// more common, the rounding errors are larger.
constexpr float P = .625f, Q = 1.375f, PP = P * P, QQ = Q * Q, NP = 1 / (2 * PP * (PP - QQ)), NQ = 1 / (2 * QQ * (QQ - PP));
constexpr float FILTER_VALUES[6][3] = {{1 / (PP * QQ), 0, 0}, {NP, NP * P, NP * PP}, {NP, -NP * P, NP * PP}, {NQ, NQ * Q, NQ * QQ}, {NQ, -NQ * Q, NQ * QQ}, {0, 0, 1}};
inline void intoValues(const vec* i, int s, vec* o, int t) {
    const vec a = i[0], b = i[s], c = i[2 * s], d = i[3 * s], e = i[4 * s], f = i[5 * s];
    const vec p = e - (real)QQ * c, q = (real)P * d - (real)(P * QQ) * b, u = e - (real)PP * c, v = (real)Q * d - (real)(PP * Q) * b;
    o[0] = (real)(PP * QQ) * a - (real)(PP + QQ) * c + e;
    o[t] = p + q; o[2 * t] = p - q; o[3 * t] = u + v; o[4 * t] = u - v;
    o[5 * t] = (real)(PP * QQ) * b - (real)(PP + QQ) * d + f;
}
inline void fromValues(const vec* i, int s, vec* o, int t) {
    const vec p = i[s] + i[2 * s], q = i[s] - i[2 * s], u = i[3 * s] + i[4 * s], v = i[3 * s] - i[4 * s];
    o[0] = i[0] + p + u;
    o[t] = (real)P * q + (real)Q * v;
    o[2 * t] = (real)PP * p + (real)QQ * u;
    o[3 * t] = (real)(P * PP) * q + (real)(Q * QQ) * v + i[5 * s];
}

constexpr int BATCH = 24;  // squares that are worked on together
constexpr int PART = 2;    // sums are put together from sums of this many vectors, which keeps rounding errors small

// b = a * w for R rows. Rows of a have n vectors, rows of b get W of them.
template <int K, int R, int W> inline void multiplyLane(const vec (&x)[R], const vec* w, vec (&s)[R][W]) {
    for (int r = 0; r < R; r++) {
#if defined(__aarch64__)
        const vec v = __builtin_shufflevector(x[r], x[r], K, K, K, K, K, K, K, K);  // becomes a part of the multiplication
#else
        const vec v = vec{} + x[r][K];
#endif
        for (int c = 0; c < W; c++) s[r][c] += v * w[c];
    }
}
template <int R, int W> inline void multiply(const vec* a, const vec* w, vec* b, int n, int stride) {
    for (int r = 0; r < R; r++) for (int c = 0; c < W; c++) b[r * stride + c] = vec{};
    for (int from = 0; from < n; from += PART) {
        vec s[R][W] = {};
        for (int g = from; g < std::min(n, from + PART); g++, w += 8 * W) {
            vec x[R];
            for (int r = 0; r < R; r++) x[r] = a[r * n + g];
            multiplyLane<0>(x, w, s); multiplyLane<1>(x, w + W, s); multiplyLane<2>(x, w + 2 * W, s); multiplyLane<3>(x, w + 3 * W, s);
            multiplyLane<4>(x, w + 4 * W, s); multiplyLane<5>(x, w + 5 * W, s); multiplyLane<6>(x, w + 6 * W, s); multiplyLane<7>(x, w + 7 * W, s);
        }
        for (int r = 0; r < R; r++) for (int c = 0; c < W; c++) b[r * stride + c] += s[r][c];
    }
}
template <int W> void multiplyAll(const vec* a, const vec* w, vec* b, int rows, int n, int stride) {
    constexpr int R = sizeof(vec) == 16 ? 8 : 6;  // as many as there are registers for
    int r = 0;
    for (; r + R <= rows; r += R) multiply<R, W>(a + r * n, w, b + r * stride, n, stride);
    for (; r < rows; r++) multiply<1, W>(a + r * n, w, b + r * stride, n, stride);
}

inline vec positive(vec v) { return v > 0 ? v : vec{}; }

}  // namespace

Network::Network(const uint8_t* model, size_t bytes) {
    int32_t head[4];  // steps, tensors, which one is the result, weights
    if (bytes < sizeof head) return;
    std::memcpy(head, model, sizeof head);
    if (head[0] < 1 || head[1] < 2 || head[3] < 1 || bytes != sizeof head + head[0] * sizeof(Step) + head[3] * (size_t)2) return;
    steps_.resize(head[0]);
    std::memcpy(steps_.data(), model + sizeof head, head[0] * sizeof(Step));
    std::vector<uint16_t> half(head[3]);
    std::memcpy(half.data(), model + sizeof head + head[0] * sizeof(Step), head[3] * (size_t)2);
    std::vector<float> weights(half.size());
    for (size_t i = 0; i < half.size(); i++) weights[i] = fromHalf(half[i]);
    end_ = head[2];
    weights_.resize(steps_.size()); bias_.resize(steps_.size());
    for (size_t i = 0; i < steps_.size(); i++) if (steps_[i].kind == FILTER) prepare(i, weights);
    plan(head[1]);
}

// Decides where in memory every tensor lies. Those that are needed at the same time must not overlap. What gets joined
// is written to where the joined tensor will be, so that there is nothing left to do for that step.
void Network::plan(int count) {
    tensors_.assign(count, {});
    tensors_[0].channels = 3; tensors_[0].side = SIZE;
    std::vector<int> first(count), last(count);
    last[end_] = (int)steps_.size();
    for (int i = 0; i < (int)steps_.size(); i++) {
        const Step& s = steps_[i];
        const Tensor& a = tensors_[s.a];
        Tensor& r = tensors_[s.out];
        r.channels = s.kind == FILTER ? s.to : s.kind == JOIN ? a.channels + tensors_[s.b].channels : a.channels;
        r.side = s.kind == HALVE ? (a.side + 1) / 2 : s.kind == ENLARGE ? tensors_[s.b].side : a.side;
        first[s.out] = i;
        for (int k : {s.a, s.b}) if (k >= 0) last[k] = std::max(last[k], i);
    }
    std::vector<int> home(count, -1), order;
    std::vector<size_t> offset(count);
    for (int i = (int)steps_.size() - 1; i >= 0; i--) {
        const Step& s = steps_[i];
        if (s.kind != JOIN && s.kind != ADD) continue;
        for (int k : {s.a, s.b}) {
            if (last[k] != i || home[k] >= 0 || (s.kind == ADD ? k == s.b : tensors_[s.a].channels % 8 != 0)) continue;
            home[k] = s.out; offset[k] = s.kind == JOIN && k == s.b ? tensors_[s.a].size() : 0;
        }
    }
    for (int i = 0; i < count; i++) {
        size_t at = 0;
        int k = i;
        for (; home[k] >= 0; k = home[k]) at += offset[k];
        if (k == i) order.push_back(i);
        else { first[k] = std::min(first[k], first[i]); home[i] = k; offset[i] = at; }
    }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return tensors_[a].size() > tensors_[b].size(); });
    for (size_t n = 0; n < order.size(); n++) {
        const int i = order[n];
        Tensor& t = tensors_[i];
        std::vector<const Tensor*> near;
        for (size_t m = 0; m < n; m++) if (first[order[m]] <= last[i] && first[i] <= last[order[m]]) near.push_back(&tensors_[order[m]]);
        std::sort(near.begin(), near.end(), [](const Tensor* a, const Tensor* b) { return a->at < b->at; });
        for (const Tensor* o : near) if (t.at + t.size() > o->at) t.at = std::max(t.at, o->at + o->size());
        memory_ = std::max(memory_, t.at + t.size());
    }
    for (int i = 0; i < count; i++) if (home[i] >= 0) tensors_[i].at = tensors_[home[i]].at + offset[i];
}

// Sorts the weights of a filter in the order in which they are needed.
void Network::prepare(size_t step, const std::vector<float>& weights) {
    const Step& s = steps_[step];
    const float* k = &weights[s.weights];
    const int in = (s.from + 7) / 8 * 8, out = (s.to + 7) / 8, wide = winograd(s) && out % 2 == 0 ? 2 : 1;
    const int parts = winograd(s) ? 36 : s.width * s.width;
    std::vector<vec>& w = weights_[step];
    w.assign((size_t)parts * out * in, vec{});
    for (int a = 0; a < s.to; a++)
        for (int b = 0; b < s.from; b++, k += s.width * s.width) {
            auto weight = [&](int part, float v) { w[((size_t)part * out + a / 8 / wide * wide) * in + b * wide + a / 8 % wide][a % 8] = (real)v; };
            if (!winograd(s)) { for (int i = 0; i < parts; i++) weight(i, k[i]); continue; }
            float t[6][3];
            const auto& f = FILTER_VALUES;
            for (int i = 0; i < 6; i++) for (int j = 0; j < 3; j++) t[i][j] = f[i][0] * k[j] + f[i][1] * k[3 + j] + f[i][2] * k[6 + j];
            for (int i = 0; i < 36; i++) weight(i, t[i / 6][0] * f[i % 6][0] + t[i / 6][1] * f[i % 6][1] + t[i / 6][2] * f[i % 6][2]);
        }
    bias_[step].assign(out, vec{});
    for (int a = 0; a < s.to; a++) bias_[step][a / 8][a % 8] = (real)k[a];
}

// Works on some rows of squares.
void Network::filter(size_t step, vec* memory, int from, int to) const {
    const Step& s = steps_[step];
    const Tensor &x = tensors_[s.a], &r = tensors_[s.out];
    const int in = x.groups(), out = r.groups(), side = x.side, across = (side + 3) / 4;
    std::vector<vec> a((size_t)36 * BATCH * in), b((size_t)36 * BATCH * out);
    for (int y = from; y < to; y++)
        for (int left = 0; left < across; left += BATCH) {
            const int n = std::min(BATCH, across - left);
            for (int g = 0; g < in; g++)
                for (int t = 0; t < n; t++) {
                    const int x0 = (left + t) * 4 - 1, y0 = y * 4 - 1;
                    const bool inside = x0 >= 0 && y0 >= 0 && x0 + 6 <= side && y0 + 6 <= side;
                    vec d[36], e[36];
                    const vec* p = d;
                    if (inside) p = row(memory, x, g, y0) + x0;
                    else for (int i = 0; i < 36; i++) {
                        const int u = x0 + i % 6, v = y0 + i / 6;
                        d[i] = u < 0 || v < 0 || u >= side || v >= side ? vec{} : row(memory, x, g, v)[u];
                    }
                    for (int i = 0; i < 6; i++) intoValues(p + i, inside ? side : 6, e + i, 6);
                    for (int j = 0; j < 6; j++) intoValues(e + j * 6, 1, &a[((size_t)j * 6 * BATCH + t) * in + g], BATCH * in);
                }
            for (int i = 0; i < 36; i++) {
                const vec *p = &a[(size_t)i * BATCH * in], *w = &weights_[step][(size_t)i * out * in * 8];
                vec* q = &b[(size_t)i * BATCH * out];
                if (out % 2) for (int g = 0; g < out; g++) multiplyAll<1>(p, w + g * in * 8, q + g, n, in, out);
                else for (int g = 0; g < out; g += 2) multiplyAll<2>(p, w + g * in * 8, q + g, n, in, out);
            }
            for (int g = 0; g < out; g++)
                for (int t = 0; t < n; t++) {
                    const vec bias = bias_[step][g];
                    vec e[24];
                    for (int i = 0; i < 6; i++) fromValues(&b[((size_t)i * BATCH + t) * out + g], 6 * BATCH * out, e + i, 6);
                    for (int j = 0; j < 4 && y * 4 + j < side; j++) {
                        vec f[4], *o = row(memory, r, g, y * 4 + j) + (left + t) * 4;
                        fromValues(e + j * 6, 1, f, 1);
                        for (int i = 0; i < 4 && (left + t) * 4 + i < side; i++) o[i] = s.relu ? positive(f[i] + bias) : f[i] + bias;
                    }
                }
        }
}

// The same for other filters, which are only used where the picture is small.
void Network::filterPlain(size_t step, vec* memory, int from, int to) const {
    const Step& s = steps_[step];
    const Tensor &x = tensors_[s.a], &r = tensors_[s.out];
    const int in = x.groups(), out = r.groups(), side = x.side;
    for (int g = 0; g < out; g++)
        for (int y = from; y < to; y++)
            for (int i = 0; i < side; i++) {
                vec v = bias_[step][g];
                for (int k = 0; k < s.width * s.width; k++) {
                    const int v0 = y + (k / s.width - s.width / 2) * s.spread, u0 = i + (k % s.width - s.width / 2) * s.spread;
                    if (v0 < 0 || u0 < 0 || v0 >= side || u0 >= side) continue;
                    const vec* w = &weights_[step][((size_t)k * out + g) * in * 8];
                    for (int c = 0; c < in; c++) {
                        const vec p = row(memory, x, c, v0)[u0];
                        for (int l = 0; l < 8; l++) v += (vec{} + p[l]) * w[c * 8 + l];
                    }
                }
                row(memory, r, g, y)[i] = s.relu ? positive(v) : v;
            }
}

void Network::enlarge(size_t step, vec* memory) const {
    const Tensor &a = tensors_[steps_[step].a], &r = tensors_[steps_[step].out];
    struct Mix { int a, b; real u, v; };
    std::vector<Mix> mix(r.side);
    for (int i = 0; i < r.side; i++) {
        const float p = std::clamp(((float)i + .5f) * (float)a.side / (float)r.side - .5f, 0.f, (float)a.side - 1), u = p - std::floor(p);
        mix[i] = {(int)p, std::min((int)p + 1, a.side - 1), (real)(1 - u), (real)u};
    }
    for (int g = 0; g < a.groups(); g++)
        for (int y = 0; y < r.side; y++) {
            const Mix& m = mix[y];
            const vec *p = row(memory, a, g, m.a), *q = row(memory, a, g, m.b);
            vec* o = row(memory, r, g, y);
            for (int i = 0; i < r.side; i++) { const Mix& n = mix[i]; o[i] = (p[n.a] * n.u + p[n.b] * n.v) * m.u + (q[n.a] * n.u + q[n.b] * n.v) * m.v; }
        }
}

std::vector<float> Network::run(const std::vector<float>& in, int threads) const {
    std::unique_ptr<vec[]> own;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!spare_.empty()) { own = std::move(spare_.back()); spare_.pop_back(); }
    }
    if (!own) own.reset(new vec[memory_]);
    vec* m = own.get();
    for (int i = 0; i < SIZE * SIZE; i++) m[tensors_[0].at + i] = vec{(real)in[i * 3], (real)in[i * 3 + 1], (real)in[i * 3 + 2]};
    for (size_t i = 0; i < steps_.size(); i++) {
        const Step& s = steps_[i];
        const Tensor &a = tensors_[s.a], &r = tensors_[s.out];
        vec* o = m + r.at;
        const vec* p = m + a.at;
        const size_t n = r.size();
        switch (s.kind) {
            case FILTER: {
                auto part = [&](int from, int to) { if (winograd(s)) filter(i, m, from, to); else filterPlain(i, m, from, to); };
                const int rows = winograd(s) ? (a.side + 3) / 4 : a.side;
                if (threads < 2 || rows < 2 * threads) part(0, rows);
                else parallelFor(rows, std::max(1, rows / (4 * threads)), [&](int from, int to, int) { part(from, to); });
                break;
            }
            case HALVE:
                for (int g = 0; g < a.groups(); g++)
                    for (int y = 0; y < r.side; y++) {
                        const vec *u = row(m, a, g, 2 * y), *v = row(m, a, g, std::min(2 * y + 1, a.side - 1));
                        for (int x = 0; x < r.side; x++) {
                            const int x0 = 2 * x, x1 = std::min(2 * x + 1, a.side - 1);
                            const vec c = u[x0] > u[x1] ? u[x0] : u[x1], d = v[x0] > v[x1] ? v[x0] : v[x1];
                            *o++ = c > d ? c : d;
                        }
                    }
                break;
            case ENLARGE: enlarge(i, m); break;
            case JOIN: {
                const Tensor& b = tensors_[s.b];
                const size_t pixels = (size_t)a.side * a.side;
                if (a.channels % 8 == 0) {
                    if (o != p) std::copy(p, p + a.size(), o);
                    if (r.at + a.size() != b.at) std::copy(m + b.at, m + b.at + b.size(), o + a.size());
                } else for (int c = 0; c < r.channels; c++) {
                    const int k = c < a.channels ? c : c - a.channels;
                    const vec* from = (c < a.channels ? p : m + b.at) + k / 8 * pixels;
                    for (size_t x = 0; x < pixels; x++) o[c / 8 * pixels + x][c % 8] = from[x][k % 8];
                }
                break;
            }
            case ADD: for (size_t x = 0; x < n; x++) o[x] = p[x] + m[tensors_[s.b].at + x]; break;
            case SIGMOID: for (size_t x = 0; x < n; x++) for (int c = 0; c < 8; c++) o[x][c] = (real)(1 / (1 + std::exp(-(float)p[x][c]))); break;
        }
    }
    std::vector<float> out(SIZE * SIZE);
    for (int i = 0; i < SIZE * SIZE; i++) out[i] = (float)m[tensors_[end_].at + i][0];
    std::lock_guard<std::mutex> lock(mu_);
    spare_.push_back(std::move(own));
    return out;
}

}  // namespace mosaic
