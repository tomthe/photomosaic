#include "placements.h"

namespace mosaic {

void halfExtent(float theta, float aspect, float& ex, float& ey) {
    float tw = std::sqrt(aspect), th = 1 / tw, c = std::fabs(std::cos(theta)), s = std::fabs(std::sin(theta));
    ex = (c * tw + s * th) / 2;
    ey = (s * tw + c * th) / 2;
}

void clampPlacement(Xform& x, int w, int h, float aspect, float zoomMax) {
    float ex, ey;
    halfExtent(x.theta, aspect, ex, ey);
    float smax = std::min(w / 2.f / ex, h / 2.f / ey);
    x.s = std::clamp(x.s, smax / zoomMax, smax);
    ex *= x.s; ey *= x.s;
    x.cx = ex * 2 >= w ? w / 2.f : std::clamp(x.cx, ex, w - ex);
    x.cy = ey * 2 >= h ? h / 2.f : std::clamp(x.cy, ey, h - ey);
}

Shots::Block& Shots::next() {
    if (n == (int)x.size()) {
        const size_t size = std::max(64, 2 * n);
        blocks.resize(size / 8); tails.resize(size); x.resize(size);
    }
    Block& b = blocks[n / 8];
    if (n % 8 == 0) std::fill_n(b.bias, 8, 1e30f);
    return b;
}

void Shots::add(const Desc& d, const Xform& xf, float bias) {
    Block& b = next();
    const int i = n % 8;
    b.y[i] = d.y; b.cb[i] = d.cb; b.cr[i] = d.cr; b.sx[i] = d.sx; b.sy[i] = d.sy; b.norm[i] = std::sqrt(d.power); b.bias[i] = bias;
    for (int g = 0; g < HALF; g += 4) std::memcpy(b.head + 8 * g + 4 * i, d.code.ac + g, 4);
    std::memcpy(tails[n].ac, d.code.ac + HALF, HALF);
    x[n] = xf;
    n++;
}

void Shots::add(const Shots& from, int k) {
    Block& b = next();
    const Block& o = from.blocks[k / 8];
    const int i = n % 8, j = k % 8;
    b.y[i] = o.y[j]; b.cb[i] = o.cb[j]; b.cr[i] = o.cr[j]; b.sx[i] = o.sx[j]; b.sy[i] = o.sy[j]; b.norm[i] = o.norm[j]; b.bias[i] = o.bias[j];
    for (int g = 0; g < HALF; g += 4) std::memcpy(b.head + 8 * g + 4 * i, o.head + 8 * g + 4 * j, 4);
    tails[n] = from.tails[k]; x[n] = from.x[k];
    n++;
}

PhotoScanner::PhotoScanner(const Settings& s, const Coder& c, bool dense)
    : coder_(c), lively_(s.lively), whole_(s.whole), step_(dense ? .4f : .3f) {
    const int side = dense && s.maxTilt > .5f ? (int)std::ceil(s.maxTilt / 12.5f) : 0;
    for (int a = -side; a <= side; a++) {
        float t = side ? (float)(s.maxTilt * M_PI / 180 * a / side) : 0;
        views_.push_back({t, std::cos(t), std::sin(t), {}, false});
    }
    if (dense) {
        const int steps = (int)std::lrint(std::log(std::max(1.f, s.zoom)) / std::log(1.4f));
        for (int z = 0; z <= steps; z++) zooms_.push_back(steps ? std::pow(s.zoom, (float)z / steps) : 1);
    } else {
        zooms_ = {1, std::sqrt(std::max(1.f, s.zoom))};
    }
}

bool PhotoScanner::load(const Image& im) {
    im_ = im;
    if (!im.w) return false;
    unit_ = (float)std::max(im.w, im.h) / SIZE;
    w_ = im.w / unit_; h_ = im.h / unit_;
    for (View& v : views_) v.ready = false;
    return true;
}

void PhotoScanner::prepare(View& v) {
    const float s = std::fabs(v.sn), ux = v.cs * unit_, uy = v.sn * unit_;
    v.r.resize(2 * (int)std::ceil((v.cs * w_ + s * h_) / 2 - 1e-3f), 2 * (int)std::ceil((s * w_ + v.cs * h_) / 2 - 1e-3f));
    sampleGrid(im_, im_.w / 2.f, im_.h / 2.f, ux * v.r.w, uy * v.r.w, -uy * v.r.h, ux * v.r.h, v.r.w, v.r.h,
               v.r.y.data(), v.r.cb.data(), v.r.cr.data());
    v.ready = true;
}

void PhotoScanner::shots(float aspect, bool tilted, Shots& out) {
    out.clear();
    const float ra = std::sqrt(aspect);
    for (View& v : views_) {
        if ((v.theta != 0) != tilted) continue;
        if (!v.ready) prepare(v);
        float ex, ey;
        halfExtent(v.theta, aspect, ex, ey);
        const float smax = std::min(w_ / 2 / ex, h_ / 2 / ey);
        for (float zoom : zooms_) {
            float s = smax / zoom;
            const int w = std::clamp(2 * (int)std::lrint(s * ra / 2), 4, v.r.w), h = std::clamp(2 * (int)std::lrint(s / ra / 2), 4, v.r.h);
            s = std::sqrt((float)w * h);
            // The centre may move by fx, fy along the axes of the photo.
            const float fx = std::max(0.f, w_ / 2 - ex * s), fy = std::max(0.f, h_ / 2 - ey * s);
            const float reach = v.cs * fx + std::fabs(v.sn) * fy;
            const int nx = 1 + std::min(4, (int)std::lrint(2 * reach / (step_ * w)));
            const float cut = cutPenalty(w * h / (w_ * h_), whole_);
            auto even = [](float centre, int size, int limit) {
                return std::clamp(2 * (int)std::lrint((limit * .5f + centre - size * .5f) / 2), 0, limit - size);
            };
            for (int i = 0, lastX = -1; i < nx; i++) {
                float dx = nx > 1 ? reach * (2.f * i / (nx - 1) - 1) : 0;
                float lo = (-fy - v.sn * dx) / v.cs, hi = (fy - v.sn * dx) / v.cs;
                if (std::fabs(v.sn) > 1e-3f) {
                    float a = (v.cs * dx - fx) / v.sn, b = (v.cs * dx + fx) / v.sn;
                    lo = std::max(lo, std::min(a, b)); hi = std::min(hi, std::max(a, b));
                    if (hi < lo) lo = hi = (lo + hi) / 2;
                }
                const int x0 = even(dx, w, v.r.w);
                if (x0 == lastX) continue;
                lastX = x0;
                const int ny = 1 + std::min(4, (int)std::lrint((hi - lo) / (step_ * h)));
                const int top = even(ny > 1 ? lo : (lo + hi) / 2, h, v.r.h), bottom = ny > 1 ? even(hi, h, v.r.h) : top;
                rows_.rows(v.r, x0, w, top, bottom + h);
                for (int j = 0, lastY = -1; j < ny; j++) {
                    const int y0 = ny > 1 ? std::clamp(even(lo + (hi - lo) * j / (ny - 1), h, v.r.h), top, bottom) : top;
                    if (y0 == lastY) continue;
                    lastY = y0;
                    Desc d;
                    rows_.describe(y0, h, coder_, d);
                    float mx = x0 + (w - v.r.w) * .5f, my = y0 + (h - v.r.h) * .5f;
                    Xform xf{(w_ / 2 + v.cs * mx - v.sn * my) * unit_, (h_ / 2 + v.sn * mx + v.cs * my) * unit_, s * unit_, v.theta, false};
                    out.add(d, xf, dullness(d.energy, lively_) + cut);
                }
            }
        }
    }
}

Query::Query(const Desc& d)
    : y(d.y), cb(d.cb), cr(d.cr), sx(d.sx), sy(d.sy), power(d.power), norm(std::sqrt(d.power)), code(d.code), mirrored(Coder::mirrored(d.code)) {}

Metric::Metric(const Settings& s, const Coder& c)
    : rangeY(s.rangeY()), rangeC(s.rangeC()), slopeY(RAMP * s.slopeY()), wY(s.colourWeight()), wC(CHROMA * s.colourWeight()),
      wS(c.slope), gainLo(s.gainLo()), gainHi(s.gainHi()), perUnit(c.perUnit), slack(c.slack), mirror(s.mirror) {}

}  // namespace mosaic
