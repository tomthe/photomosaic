#include "coverage.h"
#include "renderer.h"
#include "simd.h"

namespace mosaic {

namespace {

constexpr float SHADOW = .0018f;                // blur of shadows as a fraction of the mosaic's width
constexpr float SHADE = .44f, CUT_SHADE = .3f;  // their strength for whole photos and for pieces of them

typedef uint32_t v8u __attribute__((vector_size(32)));
constexpr int A = 24, R = 16, G = 8, B = 0;  // positions in a pixel
const v8i LANES{0, 1, 2, 3, 4, 5, 6, 7};

inline v8f channel(v8u px, int shift) { return __builtin_convertvector((v8i)((px >> shift) & 255), v8f); }

inline v8u pack(v8f r, v8f g, v8f b, v8f a) {
    auto byte = [](v8f v) { return (v8u)__builtin_convertvector(min8(max8(v, v8f{}), splat8(255)) + .5f, v8i); };
    return byte(r) << R | byte(g) << G | byte(b) << B | byte(a) << A;
}

inline void darken(uint32_t* out, int n, v8f keep) {
    v8u px{};
    std::memcpy(&px, out, 4 * (size_t)n);
    px = pack(channel(px, R) * keep, channel(px, G) * keep, channel(px, B) * keep, channel(px, A));
    std::memcpy(out, &px, 4 * (size_t)n);
}

// Darkens the canvas like a blurred rectangle with half the sides hw and hh, all in pixels.
void drawShadow(const Canvas& c, float cx, float cy, float hw, float hh, float cosA, float sinA) {
    const float reach = 2.2f * std::max(.5f, SHADOW * c.scale), ex = std::fabs(cosA) * hw + std::fabs(sinA) * hh + 2 * reach,
                ey = std::fabs(sinA) * hw + std::fabs(cosA) * hh + 2 * reach;
    const int x0 = std::max(c.left, (int)(cx - ex)), x1 = std::min(c.left + c.w, (int)(cx + ex) + 1);
    const int y0 = std::max(c.top, (int)(cy - ey)), y1 = std::min(c.top + c.h, (int)(cy + ey) + 1);
    auto inside = [&](v8f at, float half) {  // close to the integral of a Gaussian
        v8f t = min8(max8((half - abs8(at)) * (.5f / reach) + .5f, v8f{}), splat8(1));
        return t * t * (3 - 2 * t);
    };
    for (int y = y0; y < y1; y++) {
        uint32_t* out = c.d + (size_t)(y - c.top) * c.w + (x0 - c.left);
        const float dy = (float)y + .5f - cy;
        for (int x = x0; x < x1; x += 8, out += 8) {
            const v8f dx = __builtin_convertvector(LANES + x, v8f) + (.5f - cx);
            darken(out, std::min(8, x1 - x), 1 - SHADE * inside(dx * cosA + dy * sinA, hw) * inside(dy * cosA - dx * sinA, hh));
        }
    }
}

// The same for any shape. It is blurred on a coarse grid, which lies the same way whatever part of a mosaic is drawn.
void drawShadow(const Canvas& c, const std::vector<Pt>& outline, const std::vector<Pt>& clip) {
    static constexpr int KERNEL[7] = {1, 6, 15, 20, 15, 6, 1}, EDGE = 4, ONE = 1 << 10;
    const float cell = std::max(.5f, SHADOW * c.scale) / 1.22f;  // the kernel's standard deviation is 1.22
    auto first = [&](int v) { return (int)std::floor((float)v / cell) - EDGE; };
    auto shape = [&](std::vector<Pt> p) {
        for (Pt& v : p) v = {v.x / cell, v.y / cell};
        return Coverage(p, first(c.top), first(c.top + c.h) + 2 * EDGE + 1, first(c.left), first(c.left + c.w) + 2 * EDGE + 1);
    };
    Coverage cover = shape(outline);
    if (!clip.empty()) cover.clip(shape(clip));
    const int w = cover.x1 - cover.x0 + 2 * EDGE, h = cover.y1 - cover.y0 + 2 * EDGE;
    std::vector<int> a((size_t)w * h), b(a.size()), line(w);
    for (int y = EDGE; y < h - EDGE; y++)
        for (int x = EDGE; x < w - EDGE; x++) {
            const int v = (int)(cover.row(y - EDGE + cover.y0)[x - EDGE] * ONE + .5f);
            if (v) for (int k = 0; k < 7; k++) a[(size_t)y * w + x + k - 3] += KERNEL[k] * v;
        }
    for (int y = EDGE; y < h - EDGE; y++)
        for (int k = 0; k < 7; k++)
            for (int x = 0; x < w; x++) b[(size_t)(y + k - 3) * w + x] += KERNEL[k] * a[(size_t)y * w + x];

    // Between its cells the grid is interpolated, in steps of 1/256.
    auto position = [&](int v, int origin, int& part) {
        const float p = ((float)v + .5f) / cell - .5f, whole = std::floor(p);
        part = (int)((p - whole) * 256);
        return (int)whole - origin + EDGE;
    };
    std::vector<int> index, part;
    int x0 = c.left;
    for (int x = c.left; x < c.left + c.w; x++) {
        int f;
        const int i = position(x, cover.x0, f);
        if (i < 0) { x0 = x + 1; continue; }
        if (i + 1 >= w) break;
        index.push_back(i); part.push_back(f);
    }
    const int n = (int)index.size();
    index.resize(n + 8); part.resize(n + 8);
    for (int y = c.top; y < c.top + c.h; y++) {
        int f;
        const int j = position(y, cover.y0, f);
        if (j < 0 || j + 1 >= h) continue;
        const int *p = &b[(size_t)j * w], *q = p + w;
        int most = 0;
        for (int i = 0; i < w; i++) { line[i] = (p[i] * (256 - f) + q[i] * f) >> 8; most |= line[i]; }
        if (!most) continue;
        uint32_t* out = c.d + (size_t)(y - c.top) * c.w + (x0 - c.left);
        for (int x = 0; x < n; x += 8) {
            v8i s;
            for (int k = 0; k < 8; k++) {
                const int* e = &line[index[x + k]];
                s[k] = (e[0] * (256 - part[x + k]) + e[1] * part[x + k]) >> 8;
            }
            darken(out + x, std::min(8, n - x), 1 - __builtin_convertvector(s, v8f) * (CUT_SHADE / (ONE * 64 * 64)));
        }
    }
}

}  // namespace

void drawTile(const Canvas& c, const Placed& t, const Pixels* photo, bool overlap) {
    const float W = c.scale, cx = t.cx * W, cy = t.cy * W, hw = t.w * W / 2, hh = t.h * W / 2;
    const float ca = std::cos(t.angle), sa = std::sin(t.angle);
    std::vector<Pt> outline;
    if (t.poly.empty()) {
        const Pt corners[4] = {{-hw, -hh}, {hw, -hh}, {hw, hh}, {-hw, hh}};
        for (Pt p : corners) outline.push_back({cx + ca * p.x - sa * p.y, cy + sa * p.x + ca * p.y});
    } else {
        for (Pt p : t.poly) outline.push_back({p.x * W, p.y * W});
    }
    std::vector<Pt> clip(t.clip);
    for (Pt& v : clip) v = {v.x * W, v.y * W};
    if (overlap && t.poly.empty()) drawShadow(c, cx, cy, hw, hh, ca, sa);
    else if (overlap) drawShadow(c, outline, clip);
    Coverage cover(outline, c.top, c.top + c.h, c.left, c.left + c.w);
    if (!clip.empty()) cover.clip(Coverage(clip, cover.y0, cover.y1, cover.x0, cover.x1));
    if (photo && (photo->w < 2 || photo->h < 2)) photo = nullptr;

    // Position in the tile: (lx, ly) from its centre along its sides. Position in the photo:
    // (px, py) = centre + k * R(theta) * M * (lx, ly).
    const float k = photo ? t.s * (float)photo->w / (2 * hw) : 0, m = t.mirror ? -1.f : 1.f;
    const float ct = std::cos(t.theta), st = std::sin(t.theta);
    const float ax = k * m * ct, bx = -k * st, ay = k * m * st, by = k * ct;
    const float mx = photo ? (float)photo->w - 1.001f : 0, my = photo ? (float)photo->h - 1.001f : 0;
    const Recolor& rc = t.rc;
    const int stride = photo ? photo->w : 0;

    for (int y = cover.y0; y < cover.y1; y++) {
        const float* cov = cover.row(y);
        int from = std::max(cover.x0, c.left), to = std::min(cover.x1, c.left + c.w);
        while (from < to && cov[from - cover.x0] == 0) from++;
        while (from < to && cov[to - 1 - cover.x0] == 0) to--;
        uint32_t* out = c.d + (size_t)(y - c.top) * c.w + (from - c.left);
        // Everything depends on absolute positions only, so redrawing a part gives exactly the same pixels.
        const float dy = (float)y + .5f - cy, lx0 = ca * (.5f - cx) + sa * dy, ly0 = ca * dy - sa * (.5f - cx);
        for (int x = from; x < to; x += 8, out += 8) {
            const v8f at = __builtin_convertvector(LANES + x, v8f), share = load8(cov + (x - cover.x0));
            const size_t bytes = 4 * (size_t)std::min(8, to - x);
            v8f r = splat8(128), g = r, b = r;
            if (photo) {
                const v8f lx = lx0 + at * ca, ly = ly0 - at * sa;
                v8f px = min8(max8(ax * lx + bx * ly + (t.x * (float)photo->w - .5f), v8f{}), splat8(mx));
                v8f py = min8(max8(ay * lx + by * ly + (t.y * (float)photo->h - .5f), v8f{}), splat8(my));
                const v8i ix = __builtin_convertvector(px, v8i), iy = __builtin_convertvector(py, v8i), i = iy * stride + ix;
                px -= __builtin_convertvector(ix, v8f); py -= __builtin_convertvector(iy, v8f);
                v8u p00, p01, p10, p11;
                for (int j = 0; j < 8; j++) {
                    const uint32_t *q = photo->d + i[j], *below = q + stride;
                    p00[j] = q[0]; p01[j] = q[1]; p10[j] = below[0]; p11[j] = below[1];
                }
                auto blend = [&](int shift) {
                    const v8f a0 = channel(p00, shift), a1 = channel(p10, shift);
                    const v8f upper = a0 + px * (channel(p01, shift) - a0), lower = a1 + px * (channel(p11, shift) - a1);
                    return upper + py * (lower - upper);
                };
                r = blend(R); g = blend(G); b = blend(B);
                const v8f u = lx * (1 / hw), v = ly * (1 / hh), luma = .299f * r + .587f * g + .114f * b;
                const v8f add = (rc.gain - 1) * (luma - rc.meanY) + rc.shift[0] + u * rc.slopeX[0] + v * rc.slopeY[0];
                const v8f cb = rc.shift[1] + u * rc.slopeX[1] + v * rc.slopeY[1], cr = rc.shift[2] + u * rc.slopeX[2] + v * rc.slopeY[2];
                r += add + 1.402f * cr;
                g += add - .344136f * cb - .714136f * cr;
                b += add + 1.772f * cb;
            }
            auto level = [](v8f v) { return min8(max8(v, v8f{}), splat8(255)); };
            v8u old{};
            std::memcpy(&old, out, bytes);
            const v8f keep = overlap ? 1 - share : splat8(1);
            old = pack(level(r) * share + channel(old, R) * keep, level(g) * share + channel(old, G) * keep,
                       level(b) * share + channel(old, B) * keep, 255 * share + channel(old, A) * keep);
            std::memcpy(out, &old, bytes);
        }
    }
}

void drawTile(const Canvas& c, const Placed& t, const Image& im, bool overlap) {
    if (!im.w) return drawTile(c, t, (const Pixels*)nullptr, overlap);
    float step = t.s * (float)im.w / (t.w * c.scale);
    int l = 0;
    while (l + 1 < im.levels && step > 1.42f) { step /= 2; l++; }
    const Image::Plane &y = im.y[l], &cb = im.cb[l], &cr = im.cr[l];
    std::vector<uint32_t> px((size_t)y.w * y.h);
    auto level = [](float v) { return (uint32_t)std::clamp(v + .5f, 0.f, 255.f); };
    for (int j = 0; j < y.h; j++) {
        // Chroma planes have half the size: 3/4 of the closest value, 1/4 of the next one.
        const int j0 = j / 2, j1 = std::clamp(j & 1 ? j0 + 1 : j0 - 1, 0, cb.h - 1);
        for (int i = 0; i < y.w; i++) {
            const int i0 = i / 2, i1 = std::clamp(i & 1 ? i0 + 1 : i0 - 1, 0, cb.w - 1);
            auto chroma = [&](const Image::Plane& p) {
                const uint8_t *a = p.d + (size_t)j0 * p.w, *b = p.d + (size_t)j1 * p.w;
                return (float)(9 * a[i0] + 3 * (a[i1] + b[i0]) + b[i1]) / 16.f - 128;
            };
            const float v = y.d[(size_t)j * y.w + i], u = chroma(cb), w = chroma(cr);
            px[(size_t)j * y.w + i] = 255u << A | level(v + 1.402f * w) << R | level(v - .344136f * u - .714136f * w) << G |
                                      level(v + 1.772f * u) << B;
        }
    }
    const Pixels p{px.data(), y.w, y.h};
    drawTile(c, t, &p, overlap);
}

}  // namespace mosaic
