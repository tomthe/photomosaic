#include "imaging.h"
#include "simd.h"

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

void shrink(const Image::Plane& p, float cw, float ch, int w, int h, std::vector<float>& out) {
    const float fx = (float)p.w / cw, fy = (float)p.h / ch;
    out.resize((size_t)w * h);
    for (int y = 0; y < h; y++) {
        const int y0 = std::min(p.h - 1, (int)((float)y * fy)), y1 = std::clamp((int)((float)(y + 1) * fy), y0 + 1, p.h);
        for (int x = 0; x < w; x++) {
            const int x0 = std::min(p.w - 1, (int)((float)x * fx)), x1 = std::clamp((int)((float)(x + 1) * fx), x0 + 1, p.w);
            int sum = 0;
            for (int j = y0; j < y1; j++) for (int i = x0; i < x1; i++) sum += p.d[j * p.w + i];
            out[(size_t)y * w + x] = (float)sum / (float)((x1 - x0) * (y1 - y0));
        }
    }
}

// Bilinear samples at (x0, y0) + i * (dxi, dyi) + j * (dxj, dyj), clamped to the plane.
static void samplePlane(const Image::Plane& p, float x0, float y0, float dxi, float dyi, float dxj, float dyj,
                        int ni, int nj, float* out) {
    typedef uint16_t v8h __attribute__((vector_size(16)));
    const float mx = std::max(0.f, (float)p.w - 1.001f), my = std::max(0.f, (float)p.h - 1.001f);
    const int down = p.h > 1 ? p.w : 0;
    const v8f lanes{0, 1, 2, 3, 4, 5, 6, 7};
    for (int j = 0; j < nj; j++) {
        const v8f x = lanes * dxi + (x0 + dxj * (float)j), y = lanes * dyi + (y0 + dyj * (float)j);
        for (int i = 0; i < ni; i += 8) {
            v8f fx = min8(max8(x + dxi * (float)i, v8f{}), splat8(mx)), fy = min8(max8(y + dyi * (float)i, v8f{}), splat8(my));
            const v8i ix = __builtin_convertvector(fx, v8i), iy = __builtin_convertvector(fy, v8i), at = iy * p.w + ix;
            fx -= __builtin_convertvector(ix, v8f); fy -= __builtin_convertvector(iy, v8f);
            v8h a, b;  // pairs of horizontal neighbours
            for (int k = 0; k < 8; k++) {
                const uint8_t* q = p.d + at[k];
                uint16_t t;
                if (p.w > 1) { std::memcpy(&t, q, 2); a[k] = t; std::memcpy(&t, q + down, 2); b[k] = t; }
                else { a[k] = (uint16_t)(q[0] * 257); b[k] = (uint16_t)(q[down] * 257); }
            }
            const v8i c = __builtin_convertvector(a, v8i), d = __builtin_convertvector(b, v8i);
            const v8f c0 = __builtin_convertvector(c & 255, v8f), c1 = __builtin_convertvector(c >> 8, v8f);
            const v8f d0 = __builtin_convertvector(d & 255, v8f), d1 = __builtin_convertvector(d >> 8, v8f);
            const v8f upper = c0 + fx * (c1 - c0), v = upper + fy * (d0 + fx * (d1 - d0) - upper);
            if (i + 8 <= ni) store8(out + i, v); else std::memcpy(out + i, &v, sizeof(float) * (ni - i));
        }
        out += ni;
    }
}

void sampleGrid(const Image& im, float cx, float cy, float ux, float uy, float vx, float vy, int nu, int nv,
                float* y, float* cb, float* cr) {
    float step = std::sqrt(std::fabs(ux * vy - uy * vx) / (float)(nu * nv));
    int l = 0;
    while (l + 1 < im.levels && step > 1.42f) { step *= .5f; l++; }
    auto run = [&](const Image::Plane& p, int mu, int mv, float* out) {
        float kx = (float)p.w / im.w, ky = (float)p.h / im.h, iu = 1.f / mu, iv = 1.f / mv;
        float a = .5f * iu - .5f, b = .5f * iv - .5f;
        samplePlane(p, (cx + a * ux + b * vx) * kx - .5f, (cy + a * uy + b * vy) * ky - .5f, ux * iu * kx,
                    uy * iu * ky, vx * iv * kx, vy * iv * ky, mu, mv, out);
    };
    run(im.y[l], nu, nv, y);
    run(im.cb[l], nu / 2, nv / 2, cb);  // half the samples of a half-size plane: same level fits
    run(im.cr[l], nu / 2, nv / 2, cr);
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
    const unsigned chunks = (n + chunk - 1) / chunk;
    for (unsigned t = 1; t < std::min(chunks, workerCount()); t++) ts.emplace_back(work, (int)t);
    work(0);
    for (auto& t : ts) t.join();
    return !stop;
}

}  // namespace mosaic
