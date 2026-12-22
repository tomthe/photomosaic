#include <numeric>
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

Desc describeTile(const Context& c, const Tile& t) {
    constexpr int N = 16;
    Raster r;
    r.resize(N, N);
    float cs = std::cos(t.angle), sn = std::sin(t.angle);
    sampleGrid(c.target, t.cx, t.cy, cs * t.w, sn * t.w, -sn * t.h, cs * t.h, N, N, r.y.data(), r.cb.data(), r.cr.data());
    if (!t.poly.empty() || !t.mask.empty()) {
        fillHidden(c, t, N, {r.y.data()});
        fillHidden(c, t, N / 2, {r.cb.data(), r.cr.data()});
    }
    Projector p;
    p.rows(r, 0, N, 0, N);
    Desc d;
    p.describe(0, N, c.coder, d);
    return d;
}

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
    const float units = std::min(c.s.tiles * (2.5f + 8 * c.s.variation), std::max(1000.f, c.s.tiles * 4.f));
    const int maxSide = 2 + (int)std::lrint(8 * c.s.variation);
    const int gw = std::max(2, (int)std::lrint(std::sqrt(units * W / H)));
    const int gh = std::max(2, (int)std::lrint(units / gw));
    const float cw = W / gw, ch = H / gh;

    struct Leaf { int x, y, w, h, cls; };
    std::vector<Leaf> leaves;
    std::vector<float> aspects;
    for (int h = 1; h <= std::min(maxSide, gh); h++)
        for (int w = 1; w <= std::min(maxSide, gw); w++) {
            float a = w * cw / (h * ch);
            if (a > 2.05f || a < 1 / 2.05f) continue;
            aspects.push_back(a);
            for (int x = 0; x + w <= gw; x++)
                for (int y = 0; y + h <= gh; y++) leaves.push_back({x, y, w, h, 0});
        }
    AspectClasses classes(aspects);
    for (auto& l : leaves) l.cls = classes.of(l.w * cw / (l.h * ch));
    std::stable_sort(leaves.begin(), leaves.end(), [](const Leaf& a, const Leaf& b) { return a.cls < b.cls; });
    const int nLeaves = (int)leaves.size();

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
    const int unit = 16;  // raster pixels
    Raster raster;
    raster.resize(gw * unit, gh * unit);
    sampleGrid(c.target, W / 2, H / 2, W, 0, 0, H, raster.w, raster.h, raster.y.data(), raster.cb.data(), raster.cr.data());
    std::vector<Query> queries(nLeaves);
    std::vector<float> unseen(nLeaves);
    parallelFor(nLeaves, 512, [&](int b, int e, int) {
        Projector p;
        for (int i = b, x = -1, w = 0; i < e; i++) {
            const Leaf& l = leaves[i];
            if (l.x != x || l.w != w) p.rows(raster, (x = l.x) * unit, (w = l.w) * unit, 0, raster.h);
            Desc d;
            p.describe(l.y * unit, l.h * unit, c.coder, d);
            queries[i] = Query(d);
            int x0 = l.x * P.w / gw, x1 = std::max(x0 + 1, (l.x + l.w) * P.w / gw);
            int y0 = l.y * P.h / gh, y1 = std::max(y0 + 1, (l.y + l.h) * P.h / gh);
            auto sum = [&](const std::vector<double>& s) {
                size_t k = P.w + 1;
                return s[y1 * k + x1] - s[y0 * k + x1] - s[y1 * k + x0] + s[y0 * k + x0];
            };
            double n = (double)(x1 - x0) * (y1 - y0), m = sum(s1) / n;
            unseen[i] = std::max(0.f, (float)(sum(s2) / n - m * m) - d.energy);
        }
    });

    const Metric metric(c.s, c.coder);
    // For big libraries a spread-out sample is enough to judge how well a shape can be matched.
    std::vector<int> photos = c.photos;
    const size_t cap = 250;
    if (photos.size() > cap) {
        for (size_t i = 0; i < cap; i++) photos[i] = photos[i * photos.size() / cap];
        photos.resize(cap);
    }
    // All their crops per shape, in order of brightness.
    struct Pool { Shots shots; std::vector<int> photo; };
    const int nc = (int)classes.aspects.size();
    std::vector<Pool> pools(nc);
    parallelFor(nc, 1, [&](int k, int, int) {
        PhotoScanner scanner(c.s, c.coder, false);
        Shots all, one;
        std::vector<int> photo;
        for (int p : photos) {
            if (!scanner.load(c.store.image(p))) continue;
            scanner.shots(classes.aspects[k], false, one);
            for (int i = 0; i < one.n; i++) { all.add(one, i); photo.push_back(p); }
        }
        std::vector<int> order(all.n);
        std::iota(order.begin(), order.end(), 0);
        auto y = [&](int i) { return all.blocks[i / 8].y[i % 8]; };
        std::sort(order.begin(), order.end(), [&](int a, int b) { return y(a) < y(b) || (y(a) == y(b) && a < b); });
        for (int i : order) { pools[k].shots.add(all, i); pools[k].photo.push_back(photo[i]); }
    });
    std::vector<float> match(nLeaves);
    bool ok = parallelFor(nLeaves, 128, [&](int from, int to, int) {
        for (int i = from; i < to; i++) {
            const Query& q = queries[i];
            const Pool& pool = pools[leaves[i].cls];
            // The three best photos, each with its best crop.
            float cost[3] = {1e9f, 1e9f, 1e9f}, limit = 1e9f;
            int photo[3] = {-1, -1, -1};
            auto found = [&](int shot, bool, float v) {
                const int p = pool.photo[shot];
                int k = p == photo[0] ? 0 : p == photo[1] ? 1 : 2;
                if (v >= cost[k]) return;
                for (; k > 0 && v < cost[k - 1]; k--) { cost[k] = cost[k - 1]; photo[k] = photo[k - 1]; }
                cost[k] = v; photo[k] = p;
                limit = cost[2];
            };
            // Starts at the same brightness and stops where brightness alone costs too much.
            const auto& blocks = pool.shots.blocks;
            const int count = (pool.shots.n + 7) / 8;
            auto hopeless = [&](float y) { float d = std::max(0.f, std::fabs(y - q.y) - metric.rangeY); return metric.wY * d * d > limit; };
            int start = 0;
            for (int step = count; step > 0; step /= 2) while (start + step < count && blocks[start + step].y[0] <= q.y) start += step;
            for (int b = start; b < count && (blocks[b].y[0] <= q.y || !hopeless(blocks[b].y[0])); b++) metric.block(q, pool.shots, b, limit, found);
            for (int b = start - 1; b >= 0 && (blocks[b].y[7] >= q.y || !hopeless(blocks[b].y[7])); b--) metric.block(q, pool.shots, b, limit, found);
            // small libraries can have fewer than three usable photos
            const int n = photo[2] >= 0 ? 3 : photo[1] >= 0 ? 2 : 1;
            match[i] = (cost[0] + (n > 1 ? cost[1] : 0) + (n > 2 ? cost[2] : 0)) / (float)n;
        }
    }, [&](float f) { return c.progress("Planning the layout", f * .85f); });
    if (!ok) return {};

    // Costs are indexed by width and column, then height and row.
    std::vector<int> xBase(gw + 2), yBase(gh + 2);
    for (int w = 1; w <= gw; w++) xBase[w + 1] = xBase[w] + gw - w + 1;
    for (int h = 1; h <= gh; h++) yBase[h + 1] = yBase[h] + gh - h + 1;
    const size_t ny = yBase[gh + 1] + 8, total = (size_t)xBase[gw + 1] * ny;  // some more for whole vectors
    auto at = [&](int x, int y, int w, int h) { return (size_t)(xBase[w] + x) * ny + yBase[h] + y; };
    std::vector<float> leafCost(total, 1e30f), weight((size_t)gw * gh);
    for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) weight[y * gw + x] = importance(c, (x + .5f) * cw, (y + .5f) * ch);
    double sum = 0;
    for (int i = 0; i < nLeaves; i++) {
        const Leaf& l = leaves[i];
        float area = 0;  // weighted by importance
        for (int y = l.y; y < l.y + l.h; y++) for (int x = l.x; x < l.x + l.w; x++) area += weight[y * gw + x];
        float cost = (match[i] + unseen[i]) * area;
        leafCost[at(l.x, l.y, l.w, l.h)] = cost;
        sum += cost / (l.w * l.h);
    }

    auto solve = [&](float price) {
        // The lowest cost of every rectangle, for eight rows at once. What this writes beyond the last row
        // belongs to taller rectangles, which follow, or to the end of the column.
        std::vector<float> cost(total);
        std::vector<std::pair<const float*, const float*>> parts(gw + gh);
        for (int w = 1; w <= gw; w++)
            for (int h = 1; h <= gh; h++)
                for (int x = 0; x + w <= gw; x++) {
                    int n = 0;
                    for (int k = 1; k < w; k++) parts[n++] = {&cost[at(x, 0, k, h)], &cost[at(x + k, 0, w - k, h)]};
                    for (int k = 1; k < h; k++) parts[n++] = {&cost[at(x, 0, w, k)], &cost[at(x, k, w, h - k)]};
                    const size_t i = at(x, 0, w, h);
                    for (int y = 0; y <= gh - h; y += 8) {
                        v8f best = load8(&leafCost[i + y]) + price;
                        for (int k = 0; k < n; k++) best = min8(best, load8(parts[k].first + y) + load8(parts[k].second + y));
                        store8(&cost[i + y], best);
                    }
                }
        // The cuts that lead there.
        std::vector<Tile> r;
        std::function<void(int, int, int, int)> go = [&](int x, int y, int w, int h) {
            float best = leafCost[at(x, y, w, h)] + price;
            int right = 0, down = 0;
            for (int k = 1; k < w; k++) {
                float v = cost[at(x, y, k, h)] + cost[at(x + k, y, w - k, h)];
                if (v < best) { best = v; right = k; }
            }
            for (int k = 1; k < h; k++) {
                float v = cost[at(x, y, w, k)] + cost[at(x, y + k, w, h - k)];
                if (v < best) { best = v; right = 0; down = k; }
            }
            if (right) { go(x, y, right, h); go(x + right, y, w - right, h); }
            else if (down) { go(x, y, w, down); go(x, y + down, w, h - down); }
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
        parallelFor(fan, 1, [&](int b, int, int) { r[b] = solve((float)std::exp(lo + (hi - lo) * (b + 1) / (fan + 1))); });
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
