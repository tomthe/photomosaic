#include "renderer.h"
#include "simd.h"

namespace mosaic {

namespace {

constexpr float SHADOW = .0018f;  // blur of collage shadows as a fraction of the mosaic's width
constexpr float SHADE = .44f;     // and their strength

typedef uint32_t v8u __attribute__((vector_size(32)));
constexpr int A = 24, R = 16, G = 8, B = 0;  // positions in a pixel
const v8i LANES{0, 1, 2, 3, 4, 5, 6, 7};

inline v8f channel(v8u px, int shift) { return __builtin_convertvector((v8i)((px >> shift) & 255), v8f); }

inline v8u pack(v8f r, v8f g, v8f b, v8f a) {
    auto byte = [](v8f v) { return (v8u)__builtin_convertvector(min8(max8(v, v8f{}), splat8(255)) + .5f, v8i); };
    return byte(r) << R | byte(g) << G | byte(b) << B | byte(a) << A;
}

// Exact share of every pixel that a polygon covers, for the rows top to bottom.
class Coverage {
public:
    int x0, x1, y0, y1;

    Coverage(const std::vector<Pt>& p, int top, int bottom) {
        float l = 1e9f, r = -1e9f, t = 1e9f, b = -1e9f;
        for (const Pt& v : p) { l = std::min(l, v.x); r = std::max(r, v.x); t = std::min(t, v.y); b = std::max(b, v.y); }
        x0 = (int)std::floor(l); x1 = (int)std::ceil(r) + 1;
        y0 = std::max(top, (int)std::floor(t)); y1 = std::max(y0, std::min(bottom, (int)std::ceil(b)));
        stride_ = x1 - x0 + 8;  // room to read whole vectors
        a_.assign((size_t)stride_ * (y1 - y0), 0);
        for (size_t i = 0; i < p.size(); i++) edge(p[i], p[(i + 1) % p.size()]);
        for (int y = y0; y < y1; y++) {
            float sum = 0, *q = &a_[(size_t)stride_ * (y - y0)];
            for (int x = 0; x < x1 - x0; x++) {
                sum += q[x];
                float v = std::fabs(sum);
                q[x] = v < .002f ? 0 : v > .998f ? 1 : v;
            }
        }
    }
    const float* row(int y) const { return &a_[(size_t)stride_ * (y - y0)]; }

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
            l = std::max(l, 0.f); r = std::clamp(r, l, (float)(x1 - x0 - 1));  // rounding
            float* q = &a_[(size_t)stride_ * (y - y0)];
            const int first = (int)l, last = std::max(first, (int)std::ceil(r) - 1);
            float before = 0;
            for (int x = first; x <= last; x++) {
                const float s = std::max(l, (float)x), e = std::min(r, (float)(x + 1));
                const float right = first == last ? (float)(x + 1) - (l + r) / 2
                                                  : ((s - l) + (e - s) * ((float)(x + 1) - (s + e) / 2)) / (r - l);
                q[x] += d * (right - before);
                before = right;
            }
            q[last + 1] += d * (1 - before);
        }
    }
    int stride_;
    std::vector<float> a_;
};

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
            const v8f keep = 1 - SHADE * inside(dx * cosA + dy * sinA, hw) * inside(dy * cosA - dx * sinA, hh);
            const size_t bytes = 4 * (size_t)std::min(8, x1 - x);
            v8u px{};
            std::memcpy(&px, out, bytes);
            px = pack(channel(px, R) * keep, channel(px, G) * keep, channel(px, B) * keep, channel(px, A));
            std::memcpy(out, &px, bytes);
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
    if (overlap) drawShadow(c, cx, cy, hw, hh, ca, sa);
    const Coverage cover(outline, c.top, c.top + c.h);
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
