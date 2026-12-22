#include "imaging.h"

namespace mosaic {

static int half(int v) { return (v + 1) / 2; }

size_t mipBytes(int w, int h, int levels) {
    size_t n = 0;
    for (int l = 0; l < levels; l++) {
        n += (size_t)w * h + 2 * (size_t)half(w) * half(h);
        w = half(w); h = half(h);
    }
    return n;
}

Image mipView(const uint8_t* p, int w, int h, int levels) {
    Image im;
    im.w = w; im.h = h; im.levels = levels;
    for (int l = 0; l < levels; l++) {
        int cw = half(w), ch = half(h);
        im.y[l] = {p, w, h}; p += (size_t)w * h;
        im.cb[l] = {p, cw, ch}; p += (size_t)cw * ch;
        im.cr[l] = {p, cw, ch}; p += (size_t)cw * ch;
        w = cw; h = ch;
    }
    return im;
}

// Area-averaging resize of one float channel.
static void areaResize(const std::vector<float>& src, int w, int h, std::vector<float>& dst, int tw, int th) {
    auto weights = [](int from, int to, std::vector<int>& start, std::vector<std::vector<float>>& ws) {
        start.resize(to); ws.assign(to, {});
        double r = (double)from / to;
        for (int i = 0; i < to; i++) {
            double a = i * r, b = (i + 1) * r;
            if (r < 1) { double m = (a + b) / 2; a = m - .5; b = m + .5; }  // upscaling: linear filter
            int s = (int)std::floor(a), e = (int)std::ceil(b - 1e-9);
            start[i] = s;
            double sum = 0;
            for (int k = s; k < e; k++) sum += std::min<double>(b, k + 1) - std::max<double>(a, k);
            for (int k = s; k < e; k++)
                ws[i].push_back((float)((std::min<double>(b, k + 1) - std::max<double>(a, k)) / sum));
        }
    };
    std::vector<int> sx, sy;
    std::vector<std::vector<float>> wx, wy;
    weights(w, tw, sx, wx); weights(h, th, sy, wy);
    std::vector<float> tmp((size_t)tw * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < tw; x++) {
            float s = 0;
            for (size_t k = 0; k < wx[x].size(); k++)
                s += wx[x][k] * src[(size_t)y * w + std::clamp(sx[x] + (int)k, 0, w - 1)];
            tmp[(size_t)y * tw + x] = s;
        }
    dst.assign((size_t)tw * th, 0);
    for (int y = 0; y < th; y++)
        for (size_t k = 0; k < wy[y].size(); k++) {
            const float* row = &tmp[(size_t)std::clamp(sy[y] + (int)k, 0, h - 1) * tw];
            float f = wy[y][k];
            for (int x = 0; x < tw; x++) dst[(size_t)y * tw + x] += f * row[x];
        }
}

OwnedImage buildImage(const uint32_t* argb, int w, int h, int tw, int th, int levels) {
    std::vector<float> ch[3];
    for (auto& c : ch) c.resize((size_t)w * h);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        float r = (argb[i] >> 16) & 255, g = (argb[i] >> 8) & 255, b = argb[i] & 255;
        ch[0][i] = 0.299f * r + 0.587f * g + 0.114f * b;
        ch[1][i] = 128 - 0.168736f * r - 0.331264f * g + 0.5f * b;
        ch[2][i] = 128 + 0.5f * r - 0.418688f * g - 0.081312f * b;
    }
    OwnedImage o;
    o.data.resize(mipBytes(tw, th, levels));
    o.img = mipView(o.data.data(), tw, th, levels);
    auto put = [](const std::vector<float>& f, const Image::Plane& p) {
        auto* d = const_cast<uint8_t*>(p.d);
        for (size_t i = 0; i < f.size(); i++) d[i] = (uint8_t)std::clamp(f[i] + .5f, 0.f, 255.f);
    };
    for (int c = 0; c < 3; c++) {
        std::vector<float> cur = std::move(ch[c]), next;
        int cw = w, chh = h;
        for (int l = 0; l < levels; l++) {
            const Image::Plane& p = c == 0 ? o.img.y[l] : c == 1 ? o.img.cb[l] : o.img.cr[l];
            areaResize(cur, cw, chh, next, p.w, p.h);
            put(next, p);
            cur.swap(next); cw = p.w; chh = p.h;
        }
    }
    return o;
}

static void samplePlane(const Image::Plane& p, float x0, float y0, float dxi, float dyi, float dxj, float dyj,
                        int n, float* out) {
    float mx = (float)p.w - 1.001f, my = (float)p.h - 1.001f;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    int sx = p.w > 1 ? 1 : 0, sy = p.h > 1 ? p.w : 0;
    for (int j = 0; j < n; j++) {
        float x = x0 + dxj * j, y = y0 + dyj * j;
        for (int i = 0; i < n; i++, x += dxi, y += dyi) {
            float fx = std::min(std::max(x, 0.f), mx), fy = std::min(std::max(y, 0.f), my);
            int ix = (int)fx, iy = (int)fy;
            fx -= ix; fy -= iy;
            const uint8_t* q = p.d + (size_t)iy * p.w + ix;
            float a = q[0] + fx * (q[sx] - q[0]), b = q[sy] + fx * (q[sy + sx] - q[sy]);
            *out++ = a + fy * (b - a);
        }
    }
}

void sampleGrid(const Image& im, float cx, float cy, float ux, float uy, float vx, float vy, int n,
                float* y, float* cb, float* cr) {
    float step = std::sqrt(std::fabs(ux * vy - uy * vx)) / n;
    int l = 0;
    while (l + 1 < im.levels && step > 1.42f) { step *= .5f; l++; }
    auto run = [&](const Image::Plane& p, int m, float* out) {
        float kx = (float)p.w / im.w, ky = (float)p.h / im.h, inv = 1.f / m;
        float a = .5f * inv - .5f;
        samplePlane(p, (cx + a * (ux + vx)) * kx - .5f, (cy + a * (uy + vy)) * ky - .5f, ux * inv * kx,
                    uy * inv * ky, vx * inv * kx, vy * inv * ky, m, out);
    };
    run(im.y[l], n, y);
    run(im.cb[l], n / 2, cb);  // half the samples of a half-size plane: same level fits
    run(im.cr[l], n / 2, cr);
}

namespace {
struct Tables {
    float dct16[8][16], dct8[4][8];
    int yu[40], yv[40], cu[12], cv[12];
    Tables() {
        auto fill = [](float* m, int k, int n) {
            for (int u = 0; u < k; u++)
                for (int x = 0; x < n; x++)  // scaled so that squared coefficients sum to the mean square
                    m[u * n + x] = (float)((u ? std::sqrt(2.0) : 1.0) / n * std::cos(M_PI * (x + .5) * u / n));
        };
        fill(&dct16[0][0], 8, 16); fill(&dct8[0][0], 4, 8);
        auto pick = [](int k, int count, int* us, int* vs) {
            std::vector<std::pair<int, int>> c;
            for (int v = 0; v < k; v++) for (int u = 0; u < k; u++) if (u || v) c.push_back({v, u});
            std::stable_sort(c.begin(), c.end(), [](auto a, auto b) {
                return a.first * a.first + a.second * a.second < b.first * b.first + b.second * b.second; });
            for (int i = 0; i < count; i++) { vs[i] = c[i].first; us[i] = c[i].second; }
        };
        pick(8, 40, yu, yv); pick(4, 12, cu, cv);
    }
};
const Tables T;

template <int K, int N>
void dct2(const float (&m)[K][N], const float* in, float (&out)[K][K]) {
    float tmp[K][N] = {};
    for (int v = 0; v < K; v++)
        for (int y = 0; y < N; y++) {
            float f = m[v][y];
            for (int x = 0; x < N; x++) tmp[v][x] += f * in[y * N + x];
        }
    for (int v = 0; v < K; v++)
        for (int u = 0; u < K; u++) {
            float s = 0;
            for (int x = 0; x < N; x++) s += tmp[v][x] * m[u][x];
            out[v][u] = s;
        }
}
}  // namespace

DescWeights makeWeights(float lines) {
    DescWeights w;
    w.scale = 1.6f;
    for (int i = 0; i < 40; i++) {
        float f2 = (float)(T.yu[i] * T.yu[i] + T.yv[i] * T.yv[i]);
        w.w[i] = w.scale * ((1 - lines) + lines * std::sqrt(.6f + .25f * f2));
    }
    for (int i = 0; i < 12; i++) w.w[40 + i] = w.w[52 + i] = w.scale * (1.1f - .4f * lines);
    return w;
}

void describe(const float* y, const float* cb, const float* cr, const DescWeights& w, Desc& d, float* energy) {
    float cy[8][8], c1[4][4], c2[4][4];
    dct2(T.dct16, y, cy); dct2(T.dct8, cb, c1); dct2(T.dct8, cr, c2);
    auto q = [](float v) { return (int8_t)std::lrint(std::min(127.f, std::max(-127.f, v))); };
    for (int i = 0; i < 40; i++) d.ac[i] = q(cy[T.yv[i]][T.yu[i]] * w.w[i]);
    for (int i = 0; i < 12; i++) {
        d.ac[40 + i] = q(c1[T.cv[i]][T.cu[i]] * w.w[40 + i]);
        d.ac[52 + i] = q(c2[T.cv[i]][T.cu[i]] * w.w[52 + i]);
    }
    d.dc[0] = cy[0][0]; d.dc[1] = c1[0][0]; d.dc[2] = c2[0][0]; d.dc[3] = 0;
    if (energy) {
        float e = 0;
        for (int i = 0; i < 40; i++) { float v = cy[T.yv[i]][T.yu[i]]; e += v * v; }
        *energy = e;
    }
}

float dullness(float energy, float lively) { return lively * 260 * std::exp(-energy / 150); }

void mirrorDesc(const Desc& in, Desc& out) {
    out = in;
    for (int i = 0; i < 40; i++) if (T.yu[i] & 1) out.ac[i] = -in.ac[i];
    for (int i = 0; i < 12; i++) if (T.cu[i] & 1) { out.ac[40 + i] = -in.ac[40 + i]; out.ac[52 + i] = -in.ac[52 + i]; }
}

unsigned workerCount() { return std::clamp(std::thread::hardware_concurrency(), 2u, 8u); }

bool parallelFor(int n, int chunk, const std::function<void(int, int, int)>& fn,
                 const std::function<bool(float)>& tick) {
    if (n <= 0) return !tick || tick(1.f);
    std::atomic<int> next{0};
    std::atomic<bool> stop{false};
    auto work = [&](int tid) {
        while (!stop) {
            int b = next.fetch_add(chunk);
            if (b >= n) break;
            fn(b, std::min(n, b + chunk), tid);
            if (tid == 0 && tick && !tick(std::min(1.f, (float)next.load() / n))) stop = true;
        }
    };
    std::vector<std::thread> ts;
    for (unsigned t = 1; t < workerCount(); t++) ts.emplace_back(work, (int)t);
    work(0);
    for (auto& t : ts) t.join();
    return !stop;
}

}  // namespace mosaic
