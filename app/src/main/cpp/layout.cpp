#include "layout.h"

namespace mosaic {

AspectClasses::AspectClasses(const std::vector<float>& wanted) {
    std::vector<float> u(wanted);
    std::sort(u.begin(), u.end());
    for (float a : u) if (aspects.empty() || a > aspects.back() * 1.06f) aspects.push_back(a);
    if (aspects.size() > 6) {
        float lo = std::log(u.front()), hi = std::log(u.back());
        aspects.clear();
        for (int i = 0; i < 5; i++) aspects.push_back(std::exp(lo + (hi - lo) * (i + .5f) / 5));
    }
}

int AspectClasses::of(float a) const {
    int best = 0;
    for (size_t i = 1; i < aspects.size(); i++)
        if (std::fabs(std::log(a / aspects[i])) < std::fabs(std::log(a / aspects[best]))) best = (int)i;
    return best;
}

float importance(const Context& c, float x, float y) {
    float best = 0;
    for (auto& f : c.s.focus) {
        float d = std::hypot(x / c.target.w - f.x, y / c.target.w - f.y) / std::max(.01f, f.r);
        best = std::max(best, d < .8f ? 1.f : std::max(0.f, 1 - (d - .8f) / .6f));
    }
    return 1 + 8 * best;
}

static bool inside(const std::vector<Pt>& p, float x, float y) {
    bool in = false;
    for (size_t i = 0, j = p.size() - 1; i < p.size(); j = i++)
        if ((p[i].y > y) != (p[j].y > y) && x < (p[j].x - p[i].x) * (y - p[i].y) / (p[j].y - p[i].y) + p[i].x) in = !in;
    return in;
}

bool tileVisible(const Tile& t, float u, float v, float targetW, float targetH) {
    float cs = std::cos(t.angle), sn = std::sin(t.angle), a = u * t.w, b = v * t.h;
    float x = t.cx + cs * a - sn * b, y = t.cy + sn * a + cs * b;
    if (x < 0 || y < 0 || x > targetW || y > targetH) return false;
    if (!t.mask.empty()) {
        constexpr int N = Tile::MASK_N;
        int i = std::clamp((int)((u + .5f) * N), 0, N - 1), j = std::clamp((int)((v + .5f) * N), 0, N - 1);
        if (!t.mask[j * N + i]) return false;
    }
    return t.poly.empty() || inside(t.poly, x, y);
}

// Continues the visible samples smoothly into the hidden ones, so that what is hidden doesn't steer the scan.
static void fillHidden(const Context& c, const Tile& t, int n, std::initializer_list<float*> planes) {
    std::vector<uint8_t> vis(n * n);
    int count = 0;
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++)
            count += vis[j * n + i] = tileVisible(t, (i + .5f) / n - .5f, (j + .5f) / n - .5f, c.target.w, c.target.h);
    if (!count || count == n * n) return;
    for (float* p : planes) {
        float mean = 0;
        for (int i = 0; i < n * n; i++) mean += vis[i] * p[i];
        mean /= count;
        for (int i = 0; i < n * n; i++) if (!vis[i]) p[i] = mean;
        for (int it = 0; it < 12; it++)
            for (int j = 0; j < n; j++)
                for (int i = 0; i < n; i++) {
                    int k = j * n + i;
                    if (!vis[k]) p[k] = (p[i ? k - 1 : k] + p[i < n - 1 ? k + 1 : k] + p[j ? k - n : k] + p[j < n - 1 ? k + n : k]) / 4;
                }
    }
}

Desc describeTile(const Context& c, const Tile& t, float* energy) {
    float y[DESC_N * DESC_N], cb[DESC_N * DESC_N / 4], cr[DESC_N * DESC_N / 4];
    float cs = std::cos(t.angle), sn = std::sin(t.angle);
    sampleGrid(c.target, t.cx, t.cy, cs * t.w, sn * t.w, -sn * t.h, cs * t.h, DESC_N, y, cb, cr);
    if (!t.poly.empty() || !t.mask.empty()) {
        fillHidden(c, t, DESC_N, {y});
        fillHidden(c, t, DESC_N / 2, {cb, cr});
    }
    Desc d;
    describe(y, cb, cr, c.weights, d, energy);
    return d;
}

Desc describePhoto(const Context& c, const Image& im, const Xform& x, float aspect) {
    float y[DESC_N * DESC_N], cb[DESC_N * DESC_N / 4], cr[DESC_N * DESC_N / 4];
    float w = x.s * std::sqrt(aspect), h = x.s / std::sqrt(aspect);
    float cs = std::cos(x.theta), sn = std::sin(x.theta);
    sampleGrid(im, x.cx, x.cy, cs * w, sn * w, -sn * h, cs * h, DESC_N, y, cb, cr);
    Desc d;
    float energy;
    describe(y, cb, cr, c.weights, d, &energy);
    d.dc[3] = dullness(energy, c.s.lively);
    return d;
}

static void halfExtent(float theta, float aspect, float& ex, float& ey) {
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

void enumeratePlacements(int w, int h, float aspect, float maxTilt, float zoomMax, bool dense,
                         std::vector<Xform>& out) {
    out.clear();
    int sideAngles = dense && maxTilt > .5f ? (int)std::ceil(maxTilt / 12.5f) : 0;
    int zooms = zoomMax < 1.1f ? 1 : dense ? std::max(2, (int)std::lrint(std::log(zoomMax) / std::log(1.25f)) + 1) : 2;
    for (int a = -sideAngles; a <= sideAngles; a++) {
        float th = sideAngles ? (float)(maxTilt * M_PI / 180 * a / sideAngles) : 0;
        float ex, ey;
        halfExtent(th, aspect, ex, ey);
        float smax = std::min(w / 2.f / ex, h / 2.f / ey);
        for (int z = 0; z < zooms; z++) {
            float s = smax / (zooms > 1 ? std::pow(zoomMax, (float)z / (zooms - 1)) : 1);
            if (!dense && z == 1) s = smax / std::sqrt(zoomMax);
            float fx = std::max(0.f, w - 2 * ex * s), fy = std::max(0.f, h - 2 * ey * s);
            float step = s * (dense ? .25f : .3f);
            int nx = 1 + std::min(4, (int)std::lrint(fx / step)), ny = 1 + std::min(4, (int)std::lrint(fy / step));
            for (int j = 0; j < ny; j++)
                for (int i = 0; i < nx; i++)
                    out.push_back({ex * s + (nx > 1 ? fx * i / (nx - 1) : fx / 2),
                                   ey * s + (ny > 1 ? fy * j / (ny - 1) : fy / 2), s, th, false});
        }
    }
}

ScanMetric::ScanMetric(const Settings& s, const DescWeights& w)
    : rangeY(60 * s.recolor), rangeC(36 * s.recolor), wY(1.2f - .5f * s.lines), wC(2.0f - .8f * s.lines),
      acScale(1 / (w.scale * w.scale)) {}

std::vector<Tile> layoutGrid(const Context& c) {
    float W = c.target.w, H = c.target.h;
    int nx = std::max(1, (int)std::lrint(std::sqrt(c.s.tiles * W / H)));
    int ny = std::max(1, (int)std::lrint((float)c.s.tiles / nx));
    std::vector<Tile> r;
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) r.push_back({(i + .5f) * W / nx, (j + .5f) * H / ny, W / nx, H / ny, 0, {}, 0});
    return r;
}

// Finds the best way to cut the target recursively into rectangles. Every rectangle on a fine unit grid is
// matched against the library first; dynamic programming over all guillotine cuts then picks the partition
// with the lowest total error, with a price per tile that is tuned to hit the wanted tile count.
std::vector<Tile> layoutAdaptive(const Context& c) {
    if (c.s.variation < .02f) return layoutGrid(c);
    const float W = c.target.w, H = c.target.h;
    const float perTile = 2 + 5 * c.s.variation;
    const int maxSide = 2 + (int)std::lrint(6 * c.s.variation);
    const float units = c.s.tiles * perTile;
    const int gw = std::max(2, (int)std::lrint(std::sqrt(units * W / H)));
    const int gh = std::max(2, (int)std::lrint(units / gw));
    const float cw = W / gw, ch = H / gh;

    struct Leaf { int x, y, w, h, cls; float energy; float best[3]; Desc d; };
    std::vector<Leaf> leaves;
    std::vector<float> aspects;
    for (int h = 1; h <= std::min(maxSide, gh); h++)
        for (int w = 1; w <= std::min(maxSide, gw); w++) {
            float a = w * cw / (h * ch);
            if (a > 2.05f || a < 1 / 2.05f) continue;
            aspects.push_back(a);
            for (int y = 0; y + h <= gh; y++)
                for (int x = 0; x + w <= gw; x++) leaves.push_back({x, y, w, h, 0, 0, {1e9f, 1e9f, 1e9f}, {}});
        }
    AspectClasses classes(aspects);
    for (auto& l : leaves) l.cls = classes.of(l.w * cw / (l.h * ch));
    std::stable_sort(leaves.begin(), leaves.end(), [](const Leaf& a, const Leaf& b) { return a.cls < b.cls; });

    // Detail inside a tile that its descriptor can't express, i.e. detail a photo won't reproduce.
    const Image::Plane& P = c.target.y[std::min(1, c.target.levels - 1)];
    std::vector<double> s1((size_t)(P.w + 1) * (P.h + 1)), s2(s1.size());
    for (int y = 0; y < P.h; y++) {
        double a = 0, b = 0;
        for (int x = 0; x < P.w; x++) {
            double v = P.d[y * P.w + x];
            a += v; b += v * v;
            size_t i = (size_t)(y + 1) * (P.w + 1) + x + 1;
            s1[i] = s1[i - P.w - 1] + a; s2[i] = s2[i - P.w - 1] + b;
        }
    }
    parallelFor((int)leaves.size(), 256, [&](int b, int e, int) {
        for (int i = b; i < e; i++) {
            Leaf& l = leaves[i];
            float captured;
            l.d = describeTile(c, {(l.x + l.w / 2.f) * cw, (l.y + l.h / 2.f) * ch, l.w * cw, l.h * ch, 0, {}, 0}, &captured);
            int x0 = l.x * P.w / gw, x1 = std::max(x0 + 1, (l.x + l.w) * P.w / gw);
            int y0 = l.y * P.h / gh, y1 = std::max(y0 + 1, (l.y + l.h) * P.h / gh);
            auto sum = [&](const std::vector<double>& s) {
                size_t k = P.w + 1;
                return s[y1 * k + x1] - s[y0 * k + x1] - s[y1 * k + x0] + s[y0 * k + x0];
            };
            double n = (double)(x1 - x0) * (y1 - y0), m = sum(s1) / n;
            l.energy = std::max(0.f, (float)(sum(s2) / n - m * m) - captured);
        }
    });

    const ScanMetric metric(c.s, c.weights);
    const int nLeaves = (int)leaves.size();
    // For big libraries a spread-out sample is enough to judge how well a shape can be matched.
    std::vector<int> photos = c.photos;
    size_t cap = 2500;
    if (photos.size() > cap) {
        std::vector<int> t;
        for (size_t i = 0; i < cap; i++) t.push_back(photos[i * photos.size() / cap]);
        photos.swap(t);
    }
    std::vector<std::vector<float>> top(workerCount());
    bool ok = parallelFor((int)photos.size(), 16, [&](int b, int e, int tid) {
        std::vector<float>& mine = top[tid];
        if (mine.empty()) mine.assign((size_t)nLeaves * 3, 1e9f);
        std::vector<std::vector<Desc>> descs(classes.aspects.size() * (size_t)(e - b));
        std::vector<Xform> xs;
        size_t nc = classes.aspects.size();
        for (int p = b; p < e; p++) {
            Image im = c.store.image(photos[p]);
            if (!im.w) continue;
            for (size_t k = 0; k < nc; k++) {
                enumeratePlacements(im.w, im.h, classes.aspects[k], 0, c.s.zoom, false, xs);
                auto& out = descs[k * (e - b) + (p - b)];
                for (auto& x : xs) {
                    out.push_back(describePhoto(c, im, x, classes.aspects[k]));
                    if (c.s.mirror) { Desc m; mirrorDesc(out.back(), m); out.push_back(m); }
                }
            }
        }
        for (int i = 0; i < nLeaves; i++) {
            const Leaf& l = leaves[i];
            float* t = &mine[(size_t)i * 3];
            for (int p = 0; p < e - b; p++) {
                float best = t[2];
                for (const Desc& d : descs[l.cls * (size_t)(e - b) + p]) {
                    float dc = metric.dc(l.d.dc, d.dc);
                    if (dc < best) best = std::min(best, metric.full(l.d, d, dc));
                }
                if (best < t[2]) {
                    if (best < t[1]) { t[2] = t[1]; if (best < t[0]) { t[1] = t[0]; t[0] = best; } else t[1] = best; }
                    else t[2] = best;
                }
            }
        }
    }, [&](float f) { return c.progress("Planning the layout", f * .85f); });
    if (!ok) return {};

    // cost[] is indexed by width, height and position
    std::vector<int> xBase(gw + 2), yBase(gh + 2);
    for (int w = 1; w <= gw; w++) xBase[w + 1] = xBase[w] + gw - w + 1;
    for (int h = 1; h <= gh; h++) yBase[h + 1] = yBase[h] + gh - h + 1;
    const size_t ny = yBase[gh + 1], total = (size_t)xBase[gw + 1] * ny;
    auto at = [&](int x, int y, int w, int h) { return (size_t)(xBase[w] + x) * ny + yBase[h] + y; };
    std::vector<float> leafCost(total, 1e30f);
    double sum = 0;
    for (int i = 0; i < nLeaves; i++) {
        float v[3] = {1e9f, 1e9f, 1e9f};
        for (auto& m : top) {
            if (m.empty()) continue;
            for (int k = 0; k < 3; k++) {
                float x = m[(size_t)i * 3 + k];
                for (float& q : v) if (x < q) std::swap(x, q);
            }
        }
        const Leaf& l = leaves[i];
        // small libraries can have fewer than three usable matches
        float m = v[2] < 1e8f ? (v[0] + v[1] + v[2]) / 3 : v[1] < 1e8f ? (v[0] + v[1]) / 2 : v[0];
        float cost = (m + l.energy * (.7f + .6f * c.s.lines)) * l.w * l.h;
        float weight = 0;  // averaged over the units covered
        for (int y = l.y; y < l.y + l.h; y++)
            for (int x = l.x; x < l.x + l.w; x++) weight += importance(c, (x + .5f) * cw, (y + .5f) * ch);
        cost *= weight / (l.w * l.h);
        leafCost[at(l.x, l.y, l.w, l.h)] = cost;
        sum += cost / (l.w * l.h);
    }

    auto solve = [&](float price, std::vector<int16_t>& cut) {
        std::vector<float> cost(total);
        cut.assign(total, 0);
        for (int w = 1; w <= gw; w++)
            for (int h = 1; h <= gh; h++)
                for (int x = 0; x + w <= gw; x++)
                    for (int y = 0; y + h <= gh; y++) {
                        size_t i = at(x, y, w, h);
                        float best = leafCost[i] < 1e29f ? leafCost[i] + price : 1e30f;
                        int16_t how = 0;
                        for (int k = 1; k < w; k++) {
                            float v = cost[at(x, y, k, h)] + cost[at(x + k, y, w - k, h)];
                            if (v < best) { best = v; how = (int16_t)k; }
                        }
                        for (int k = 1; k < h; k++) {
                            float v = cost[at(x, y, w, k)] + cost[at(x, y + k, w, h - k)];
                            if (v < best) { best = v; how = (int16_t)-k; }
                        }
                        cost[i] = best; cut[i] = how;
                    }
    };
    auto collect = [&](const std::vector<int16_t>& cut) {
        std::vector<Tile> r;
        std::function<void(int, int, int, int)> go = [&](int x, int y, int w, int h) {
            int k = cut[at(x, y, w, h)];
            if (k > 0) { go(x, y, k, h); go(x + k, y, w - k, h); }
            else if (k < 0) { go(x, y, w, -k); go(x, y - k, w, h + k); }
            else r.push_back({(x + w / 2.f) * cw, (y + h / 2.f) * ch, w * cw, h * ch, 0, {}, 0});
        };
        go(0, 0, gw, gh);
        return r;
    };

    // Narrow the price down with several parallel solves per round.
    float mean = (float)(sum / std::max(1, nLeaves));
    double lo = std::log(mean * 1e-3), hi = std::log(mean * 1e2 + 1);
    std::vector<Tile> best;
    const int fan = 4;
    for (int round = 0; round < 4; round++) {
        std::vector<std::vector<Tile>> r(fan);
        parallelFor(fan, 1, [&](int b, int, int) {
            std::vector<int16_t> cut;
            solve((float)std::exp(lo + (hi - lo) * (b + 1) / (fan + 1)), cut);
            r[b] = collect(cut);
        });
        if (!c.progress("Planning the layout", .85f + .15f * (round + 1) / 4)) return {};
        double nlo = lo, nhi = hi;
        for (int i = 0; i < fan; i++) {
            double p = lo + (hi - lo) * (i + 1) / (fan + 1);
            if ((int)r[i].size() > c.s.tiles) nlo = std::max(nlo, p); else nhi = std::min(nhi, p);
            if (best.empty() || std::abs((int)r[i].size() - c.s.tiles) < std::abs((int)best.size() - c.s.tiles))
                best = r[i];
        }
        lo = nlo; hi = nhi;
        if ((int)best.size() == c.s.tiles) break;
    }
    return best;
}

}  // namespace mosaic
