#include <array>
#include <map>
#include <random>
#include "layout.h"

namespace mosaic {

static void blur(std::vector<float>& v, int w, int h, int r) {
    std::vector<float> t(v.size());
    auto pass = [&](const float* in, float* out, int n, int step) {
        float sum = 0;
        int count = 0;
        for (int i = 0; i < std::min(r, n); i++) { sum += in[i * step]; count++; }
        for (int i = 0; i < n; i++) {
            if (i + r < n) { sum += in[(i + r) * step]; count++; }
            if (i - r > 0) { sum -= in[(i - r - 1) * step]; count--; }
            out[i * step] = sum / count;
        }
    };
    for (int k = 0; k < 2; k++) {
        for (int y = 0; y < h; y++) pass(&v[y * w], &t[y * w], w, 1);
        for (int x = 0; x < w; x++) pass(&t[x], &v[x], h, w);
    }
}

// Blurs with a standard deviation of about s pixels.
static void soften(std::vector<float>& v, int w, int h, float s) {
    blur(v, w, h, std::max(1, (int)std::lrint((std::sqrt(1 + 6 * s * s) - 1) / 2)));
}

// Smooths texture away and stops at outlines, that is at edges that also show on a larger scale. This is the
// fast global smoother by Min et al. (2014). Larger areas get more contrast to their surroundings.
// What counts as texture is a matter of scale: the more tiles there are, the finer the details they can show.
static void simplify(std::vector<float> (&c)[3], int w, int h, int tiles) {
    const size_t n = c[0].size();
    const float unit = std::sqrt((float)n / std::max(100, tiles)) / 24;
    std::vector<float> stop(n), v, slope(n);
    for (float s : {1.f, 2.f, 4.f}) {
        std::fill(slope.begin(), slope.end(), 0.f);
        for (auto& q : c) {
            v = q;
            soften(v, w, h, s * unit);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    float a = v[y * w + std::min(w - 1, x + 1)] - v[y * w + std::max(0, x - 1)];
                    float b = v[std::min(h - 1, y + 1) * w + x] - v[std::max(0, y - 1) * w + x];
                    slope[y * w + x] += a * a + b * b;
                }
        }
        for (size_t i = 0; i < n; i++) stop[i] += s * std::sqrt(slope[i]);
    }
    v = stop;
    auto rank = [&](double share) {
        auto i = v.begin() + (size_t)(share * (n - 1));
        std::nth_element(v.begin(), i, v.end());
        return *i;
    };
    const float lo = rank(.5), hi = rank(.985);
    // How freely colours flow through a pixel.
    for (float& e : stop) e = std::exp(-9 * std::clamp((e - lo) / (hi - lo + 1e-6f), 0.f, 1.f));

    std::vector<float> ahead(std::max(w, h));
    auto flow = [&](size_t from, size_t step, int len, float amount) {
        float link = 0;
        for (int i = 0; i < len; i++) {
            const size_t p = from + i * step;
            const float next = i + 1 < len ? amount * std::min(stop[p], stop[p + step]) : 0;
            const float m = 1 / (1 + link + next - (i ? link * ahead[i - 1] : 0));
            for (auto& q : c) q[p] = (q[p] + (i ? link * q[p - step] : 0)) * m;
            ahead[i] = next * m;
            link = next;
        }
        for (int i = len - 2; i >= 0; i--)
            for (auto& q : c) q[from + i * step] += ahead[i] * q[from + (i + 1) * step];
    };
    for (float amount : {29.f, 7.f, 2.f}) {
        for (int y = 0; y < h; y++) flow((size_t)y * w, 1, w, amount * unit * unit);
        for (int x = 0; x < w; x++) flow(x, w, h, amount * unit * unit);
    }

    v = c[0];
    soften(v, w, h, 10 * unit);
    for (size_t i = 0; i < n; i++) c[0][i] += .45f * (c[0][i] - v[i]);
}

Field::Field(const Context& ctx, int pixels, float contrast) {
    const float W = ctx.target.w, H = ctx.target.h;
    k = std::max(std::sqrt(W * H / pixels), std::max(W, H) / 2000);
    cw = W / k; ch = H / k;
    w = std::max(1, (int)std::ceil(cw - 1e-3f)); h = std::max(1, (int)std::ceil(ch - 1e-3f));
    const size_t n = (size_t)w * h;
    const Image::Plane planes[3] = {ctx.target.y[0], ctx.target.cb[0], ctx.target.cr[0]};
    for (int p = 0; p < 3; p++) {
        const Image::Plane& P = planes[p];
        c[p].resize(n);
        const float fx = P.w / cw, fy = P.h / ch, scale = p ? 1.4f * contrast : contrast;
        for (int y = 0; y < h; y++) {
            int y0 = std::min(P.h - 1, (int)(y * fy)), y1 = std::clamp((int)((y + 1) * fy), y0 + 1, P.h);
            for (int x = 0; x < w; x++) {
                int x0 = std::min(P.w - 1, (int)(x * fx)), x1 = std::clamp((int)((x + 1) * fx), x0 + 1, P.w), sum = 0;
                for (int j = y0; j < y1; j++) for (int i = x0; i < x1; i++) sum += P.d[j * P.w + i];
                c[p][(size_t)y * w + x] = ((float)sum / ((x1 - x0) * (y1 - y0)) - 128) * scale;
            }
        }
    }

    simplify(c, w, h, ctx.s.tiles);

    // Tiles get smaller where there is detail and where the user asked for it.
    std::vector<float> detail(n);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float g = 0;
            for (auto& q : c) {
                float a = q[y * w + std::min(w - 1, x + 1)] - q[y * w + std::max(0, x - 1)];
                float b = q[std::min(h - 1, y + 1) * w + x] - q[std::max(0, y - 1) * w + x];
                g += a * a + b * b;
            }
            detail[y * w + x] = std::sqrt(g);
        }
    const float side = std::sqrt(cw * ch / std::max(1, ctx.s.tiles)), v = ctx.s.variation;
    blur(detail, w, h, std::max(1, (int)(side * .4f)));
    double mean = 0;
    for (float d : detail) mean += d;
    mean = mean / n + 1;
    area.resize(n);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float d = std::clamp((float)(detail[y * w + x] / mean), .12f, 4.f);
            float imp = importance(ctx, (x + .5f) * k, (y + .5f) * k);
            area[y * w + x] = std::pow(d, -.95f * v) * std::pow(imp, -.75f * std::min(1.f, 2 * v));
        }
    double inv = 0;
    for (float a : area) inv += 1 / a;
    const float norm = (float)(inv / std::max(1, ctx.s.tiles) * (cw * ch / n));
    for (float& a : area) a *= norm;
}

namespace {

struct Site { float x, y, area, c[3]; };

// Splits the canvas into strips of equal tile demand, which spreads the sites evenly.
void seed(const Field& f, const std::vector<double>& sat, float x0, float y0, float x1, float y1, int n, std::vector<Site>& out) {
    if (n <= 1) { out.push_back({(x0 + x1) / 2, (y0 + y1) / 2, 0, {}}); return; }
    auto demand = [&](float x, float y) {
        int i = std::min((int)x, f.w), j = std::min((int)y, f.h), i1 = std::min(i + 1, f.w), j1 = std::min(j + 1, f.h);
        float a = x - i, b = y - j;
        size_t s = f.w + 1;
        return (sat[j * s + i] * (1 - a) + sat[j * s + i1] * a) * (1 - b) + (sat[j1 * s + i] * (1 - a) + sat[j1 * s + i1] * a) * b;
    };
    auto sum = [&](float a, float b, float c, float d) { return demand(c, d) - demand(a, d) - demand(c, b) + demand(a, b); };
    const bool horizontal = x1 - x0 > y1 - y0;
    const int k = n / 2;
    const double want = sum(x0, y0, x1, y1) * k / n;
    float lo = horizontal ? x0 : y0, hi = horizontal ? x1 : y1;
    for (int i = 0; i < 24; i++) {
        float m = (lo + hi) / 2;
        ((horizontal ? sum(x0, y0, m, y1) : sum(x0, y0, x1, m)) < want ? lo : hi) = m;
    }
    if (horizontal) { seed(f, sat, x0, y0, lo, y1, k, out); seed(f, sat, lo, y0, x1, y1, n - k, out); }
    else { seed(f, sat, x0, y0, x1, lo, k, out); seed(f, sat, x0, lo, x1, y1, n - k, out); }
}

// Power diagram of the sites. Fails if a cell gets less than the given share of its wanted area, or if corners
// don't pair up, which only happens to symmetric inputs.
bool powerDiagram(const std::vector<Site>& s, const std::vector<float>& weight, double cw, double ch, double least, Cells& out) {
    struct P { double x, y; int edge; };  // edge: generator of the side that starts here
    const int n = (int)s.size();
    out = {};
    std::map<std::array<int, 3>, int> ids;
    std::vector<int> uses;
    std::vector<P> p, q;
    auto areaOf = [&] {
        double a = 0;
        for (size_t k = 0; k < p.size(); k++) { const P &u = p[k], &v = p[(k + 1) % p.size()]; a += u.x * v.y - v.x * u.y; }
        return a / 2;
    };
    for (int i = 0; i < n; i++) {
        p = {{0, 0, n}, {cw, 0, n + 1}, {cw, ch, n + 2}, {0, ch, n + 3}};
        for (int j = 0; j < n && !p.empty(); j++) {
            if (j == i) continue;
            double a = (double)s[j].x - s[i].x, b = (double)s[j].y - s[i].y;
            double d = ((double)s[j].x * s[j].x + (double)s[j].y * s[j].y - weight[j] - (double)s[i].x * s[i].x -
                        (double)s[i].y * s[i].y + weight[i]) / 2;
            q.clear();
            for (size_t k = 0; k < p.size(); k++) {
                const P &u = p[k], &v = p[(k + 1) % p.size()];
                double du = a * u.x + b * u.y - d, dv = a * v.x + b * v.y - d;
                if (du <= 0) q.push_back(u);
                if ((du <= 0) != (dv <= 0)) {
                    double t = du / (du - dv);
                    q.push_back({u.x + t * (v.x - u.x), u.y + t * (v.y - u.y), du <= 0 ? j : u.edge});
                }
            }
            p.swap(q);
        }
        if (p.size() < 3 || areaOf() < least * s[i].area) return false;
        std::vector<int> loop;
        for (size_t k = 0; k < p.size(); k++) {
            int e0 = p[(k + p.size() - 1) % p.size()].edge, e1 = p[k].edge;
            std::array<int, 3> key{i, e0, e1};
            std::sort(key.begin(), key.end());
            auto it = ids.emplace(key, (int)out.v.size());
            if (it.second) {
                int walls = 0;
                for (int e : {e0, e1}) if (e >= n) walls |= (e - n) & 1 ? 1 : 2;
                out.v.push_back({p[k].x, p[k].y, walls});
                uses.push_back(0);
            }
            loop.push_back(it.first->second);
            uses[it.first->second]++;
        }
        out.cells.push_back(loop);
    }
    for (size_t i = 0; i < uses.size(); i++)
        if (uses[i] != (out.v[i].walls == 3 ? 1 : out.v[i].walls ? 2 : 3)) return false;
    return true;
}

// Moves the corners of a partition so that the sides settle on the outlines in the target while the
// cells stay compact. Every accepted state is a valid partition: cells stay star-shaped around their centroid.
class Outliner {
public:
    Outliner(const Field& f, Cells& m, float variation)
        : f_(f), m_(m), evenness_(60 + 500 * (1 - variation) * (1 - variation)), sums_((size_t)(f.w + 1) * f.h), inc_(m.v.size()), energy_(m.cells.size()) {
        for (int y = 0; y < f.h; y++)
            for (int x = 0; x < f.w; x++) {
                size_t i = (size_t)y * f.w + x;
                float a = f.c[0][i], b = f.c[1][i], c = f.c[2][i];
                const Sums& s = sums_[(size_t)y * (f.w + 1) + x];
                sums_[(size_t)y * (f.w + 1) + x + 1] = {s[0] + a, s[1] + b, s[2] + c, s[3] + a * a + b * b + c * c};
            }
        for (size_t i = 0; i < m.cells.size(); i++) for (int v : m.cells[i]) inc_[v].push_back((int)i);
        for (size_t i = 0; i < m.cells.size(); i++) energy_[i] = energy((int)i);
    }

    bool run(const Tick& tick) {
        const int sweeps = 26, split = 14;
        for (int i = 0; i < sweeps; i++) {
            if (i == split) bend();
            float step = (i < split ? .22f * std::pow(.86f, (float)i) : .1f * std::pow(.82f, (float)(i - split)));
            for (size_t v = 0; v < m_.v.size(); v++) move((int)v, step, i * .4f);
            if (i > 1 && i < split && i % 2 == 0) flips();
            if (!tick((i + 1.f) / sweeps)) return false;
        }
        return true;
    }

private:
    using Sums = std::array<double, 4>;
    static constexpr double INVALID = 1e12;

    double energy(int cell) const {
        const std::vector<int>& c = m_.cells[cell];
        const size_t n = c.size();
        double area = 0, gx = 0, gy = 0, len = 0, px = 0;
        const auto& o = m_.v[c[0]];
        for (size_t i = 0; i < n; i++) {
            const auto &a = m_.v[c[i]], &b = m_.v[c[(i + 1) % n]];
            double t = (a.x - o.x) * (b.y - o.y) - (b.x - o.x) * (a.y - o.y);
            area += t; gx += t * (a.x + b.x - 2 * o.x); gy += t * (a.y + b.y - 2 * o.y);
        }
        const double A0 = m_.area[cell], side = std::sqrt(A0);
        if (area < 1e-9 * A0) return 2 * INVALID;
        gx = o.x + gx / (3 * area); gy = o.y + gy / (3 * area);
        area /= 2;

        double shape = 0, flat = 0;
        Sums s{};
        for (size_t i = 0; i < n; i++) {
            const auto &z = m_.v[c[(i + n - 1) % n]], &a = m_.v[c[i]], &b = m_.v[c[(i + 1) % n]];
            double wedge = ((a.x - gx) * (b.y - gy) - (b.x - gx) * (a.y - gy)) / A0;
            if (wedge < .02) flat += .02 - wedge;
            double ux = b.x - a.x, uy = b.y - a.y, vx = z.x - a.x, vy = z.y - a.y;
            double lu = std::sqrt(ux * ux + uy * uy) + 1e-9, lv = std::sqrt(vx * vx + vy * vy) + 1e-9;
            double cosine = (ux * vx + uy * vy) / (lu * lv), sine = (ux * vy - uy * vx) / (lu * lv);
            len += lu;
            if (sine < 0) shape += 2 * sine * sine + (cosine > 0 ? 4 : 0);
            else if (cosine > .35) shape += 6 * (cosine - .35) * (cosine - .35);
            if (lu < .3 * side) { double q = 1 - lu / (.3 * side); shape += .25 * q * q; }

            // Pixel sums inside the outline: signed row sums left of every side.
            double y0 = std::min(a.y, b.y), y1 = std::max(a.y, b.y), sign = b.y > a.y ? 1 : -1;
            int r0 = std::max(0, (int)std::ceil(y0 - .5)), r1 = std::min(f_.h - 1, (int)std::ceil(y1 - .5) - 1);
            for (int r = r0; r <= r1; r++) {
                double x = std::clamp(a.x + (b.x - a.x) * (r + .5 - a.y) / (b.y - a.y), 0., (double)f_.w);
                int xi = std::min((int)x, f_.w - 1);
                double q = x - xi;
                const Sums *p = &sums_[(size_t)r * (f_.w + 1) + xi], *p1 = p + 1;
                for (int k = 0; k < 4; k++) s[k] += sign * ((*p)[k] + q * ((*p1)[k] - (*p)[k]));
                px += sign * x;
            }
        }
        if (flat > 0) return INVALID * (1 + std::min(.9, flat));
        double colour = px > 1 ? s[3] - (s[0] * s[0] + s[1] * s[1] + s[2] * s[2]) / px : 0;
        double round = std::max(0., len * len / (4 * M_PI * area) - 1.1), size = std::log(area / A0);
        // Slivers and crumbs aren't worth any gain in accuracy: a photo needs room to be recognised.
        double sliver = std::max(0., round - .5), crumb = std::max(0., -size - .8);
        return std::max(0., colour) + A0 * (160 * round + 1500 * sliver * sliver + 500 * shape + evenness_ * size * size + 4000 * crumb * crumb);
    }

    void move(int v, float step, float turn) {
        auto& c = m_.v[v];
        if (c.walls == 3) return;
        double before = 0, side = 1e30;
        for (int i : inc_[v]) { before += energy_[i]; side = std::min(side, (double)std::sqrt(m_.area[i])); }
        const auto from = c;
        auto best = c;
        double least = before - 1e-6;
        for (int d = 0; d < 8; d++) {
            double r = step * side * (d & 1 ? .6 : 1), a = turn + d * M_PI / 4;
            c = from;
            if (!(c.walls & 1)) c.x += r * (c.walls ? (d < 4 ? 1 : -1) * (d % 4 + 1) / 4. : std::cos(a));
            if (!(c.walls & 2)) c.y += r * (c.walls ? (d < 4 ? 1 : -1) * (d % 4 + 1) / 4. : std::sin(a));
            if (c.x < 0 || c.y < 0 || c.x > f_.cw || c.y > f_.ch) continue;
            double e = 0;
            for (int i : inc_[v]) {
                double x = energy(i);
                // Only cells that start out too thin may stay so, and they have to get better.
                e += x >= INVALID && x > energy_[i] ? 1e30 : x;
                if (e >= least) break;
            }
            if (e < least) { least = e; best = c; }
        }
        c = best;
        if (best.x != from.x || best.y != from.y) for (int i : inc_[v]) energy_[i] = energy(i);
    }

    bool touches(int v, int cell) const { return std::find(inc_[v].begin(), inc_[v].end(), cell) != inc_[v].end(); }

    // Swaps the neighbours around short sides when that fits the picture better.
    void flips() {
        for (size_t l = 0; l < m_.cells.size(); l++)
            for (size_t i = 0; i < m_.cells[l].size(); i++) {
                int a = m_.cells[l][i], b = m_.cells[l][(i + 1) % m_.cells[l].size()];
                if (m_.v[a].walls || m_.v[b].walls || m_.cells[l].size() < 4) continue;
                const auto A = m_.v[a], B = m_.v[b];
                double len = std::hypot(A.x - B.x, A.y - B.y), side = std::sqrt(m_.area[l]);
                if (len > .5 * side) continue;
                int r = -1, t = -1, u = -1;
                for (int c : inc_[a]) if (c != (int)l) (touches(b, c) ? r : t) = c;
                for (int c : inc_[b]) if (c != (int)l && c != r) u = c;
                if (r < 0 || t < 0 || u < 0 || t == u || m_.cells[r].size() < 4) continue;
                bool adjacent = false;
                for (int v : m_.cells[t]) adjacent |= touches(v, u);
                if (adjacent) continue;
                const int four[4] = {(int)l, r, t, u};
                std::vector<int> old[4];
                double before = 0, after = 0;
                for (int k = 0; k < 4; k++) { old[k] = m_.cells[four[k]]; before += energy_[four[k]]; }
                // a stays with l, b with r, and the new side a-b separates t from u
                auto drop = [&](int c, int v) { auto& p = m_.cells[c]; p.erase(std::find(p.begin(), p.end(), v)); };
                auto insertBefore = [&](int c, int v, int x) { auto& p = m_.cells[c]; p.insert(std::find(p.begin(), p.end(), v), x); };
                drop((int)l, b); drop(r, a);
                insertBefore(t, a, b); insertBefore(u, b, a);
                double mx = (A.x + B.x) / 2, my = (A.y + B.y) / 2, h = std::max(len, .3 * side) / 2 / (len + 1e-9);
                double nx = -(B.y - A.y) * h, ny = (B.x - A.x) * h;  // towards l
                m_.v[a] = {mx + nx, my + ny, 0}; m_.v[b] = {mx - nx, my - ny, 0};
                double e[4];
                for (int k = 0; k < 4; k++) after += e[k] = energy(four[k]);
                if (after < before && *std::max_element(e, e + 4) < INVALID) {
                    for (int k = 0; k < 4; k++) energy_[four[k]] = e[k];
                    inc_[a] = {(int)l, t, u}; inc_[b] = {r, t, u};
                    break;
                }
                for (int k = 0; k < 4; k++) m_.cells[four[k]] = old[k];
                m_.v[a] = A; m_.v[b] = B;
            }
    }

    // Gives sides an extra corner where the outline they follow is curved.
    void bend() {
        for (size_t l = 0; l < m_.cells.size(); l++)
            for (size_t i = 0; i < m_.cells[l].size(); i++) {
                int a = m_.cells[l][i], b = m_.cells[l][(i + 1) % m_.cells[l].size()], r = -1;
                for (int c : inc_[a]) if (c > (int)l && touches(b, c)) r = c;
                const auto A = m_.v[a], B = m_.v[b];
                double side = std::sqrt(std::min(m_.area[l], r < 0 ? 0.f : m_.area[r]));
                if (r < 0 || (A.walls & B.walls) || std::hypot(A.x - B.x, A.y - B.y) < .55 * side) continue;
                const auto cl = m_.cells[l], cr = m_.cells[r];
                const int v = (int)m_.v.size();
                m_.cells[l].insert(m_.cells[l].begin() + i + 1, v);
                m_.cells[r].insert(std::find(m_.cells[r].begin(), m_.cells[r].end(), a), v);
                m_.v.push_back({});
                double before = energy_[l] + energy_[r], least = before - 60 * side * side;
                Cells::Corner best{0, 0, -1};
                for (double d : {-.3, -.22, -.15, -.09, .09, .15, .22, .3})
                    for (double t : {.35, .5, .65}) {
                        m_.v[v] = {A.x + t * (B.x - A.x) - d * (B.y - A.y), A.y + t * (B.y - A.y) + d * (B.x - A.x), 0};
                        if (m_.v[v].x < 0 || m_.v[v].y < 0 || m_.v[v].x > f_.cw || m_.v[v].y > f_.ch) continue;
                        double e = energy((int)l);
                        if (e < least) e += energy(r);
                        if (e < least && e < INVALID) { least = e; best = m_.v[v]; }
                    }
                if (best.walls < 0) { m_.v.pop_back(); m_.cells[l] = cl; m_.cells[r] = cr; continue; }
                m_.v[v] = best;
                inc_.push_back({(int)l, r});
                energy_[l] = energy((int)l); energy_[r] = energy(r);
                i++;
            }
    }

    const Field& f_;
    Cells& m_;
    double evenness_;
    std::vector<Sums> sums_;
    std::vector<std::vector<int>> inc_;  // cells around each corner
    std::vector<double> energy_;
};

}  // namespace

Cells planCells(const Field& f, int count, int variant) {
    const int n = std::max(1, count);
    std::vector<double> sat((size_t)(f.w + 1) * (f.h + 1));
    for (int y = 0; y < f.h; y++) {
        double row = 0;
        for (int x = 0; x < f.w; x++) {
            row += 1 / f.area[(size_t)y * f.w + x];
            sat[(size_t)(y + 1) * (f.w + 1) + x + 1] = sat[(size_t)y * (f.w + 1) + x + 1] + row;
        }
    }
    std::vector<Site> s;
    seed(f, sat, 0, 0, f.cw, f.ch, n, s);
    std::minstd_rand rnd(7 + variant);
    auto jitter = [&](float amount) {
        for (auto& p : s) {
            float r = amount * std::sqrt(p.area);
            p.x = std::clamp(p.x + r * ((rnd() % 2001) / 1000.f - 1), 0.f, f.cw);
            p.y = std::clamp(p.y + r * ((rnd() % 2001) / 1000.f - 1), 0.f, f.ch);
        }
    };
    for (auto& p : s) p.area = f.area[f.at(p.x, p.y)];
    jitter(variant ? .5f : .12f);
    for (auto& p : s) {
        int i = f.at(p.x, p.y);
        p.area = f.area[i];
        for (int k = 0; k < 3; k++) p.c[k] = f.c[k][i];
    }

    // Superpixels: k-means on position and colour, the position scaled by the wanted tile size.
    const int rounds = 9;
    std::vector<float> dist(f.area.size()), size(n);
    std::vector<int> owner(f.area.size());
    for (int it = 0; it < rounds; it++) {
        std::fill(dist.begin(), dist.end(), 1e30f);
        std::fill(owner.begin(), owner.end(), -1);
        const float colour = 1 / (55.f * 55.f) * std::min(1.f, it / 3.f);
        for (int i = 0; i < n; i++) {
            const Site& p = s[i];
            float r = 1.8f * std::sqrt(p.area), inv = 1 / p.area;
            int x0 = std::max(0, (int)(p.x - r)), x1 = std::min(f.w - 1, (int)(p.x + r));
            int y0 = std::max(0, (int)(p.y - r)), y1 = std::min(f.h - 1, (int)(p.y + r));
            for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++) {
                    size_t j = (size_t)y * f.w + x;
                    float a = x + .5f - p.x, b = y + .5f - p.y, d = (a * a + b * b) * inv;
                    if (d >= dist[j]) continue;
                    for (int k = 0; k < 3; k++) { float q = f.c[k][j] - p.c[k]; d += colour * q * q; }
                    if (d < dist[j]) { dist[j] = d; owner[j] = i; }
                }
        }
        struct Acc { double w = 0, x = 0, y = 0, c[3] = {}, n = 0; };
        std::vector<Acc> acc(n);
        for (int y = 0; y < f.h; y++)
            for (int x = 0; x < f.w; x++) {
                size_t j = (size_t)y * f.w + x;
                if (owner[j] < 0) continue;
                Acc& a = acc[owner[j]];
                double w = 1 / f.area[j];
                a.w += w; a.x += w * (x + .5); a.y += w * (y + .5); a.n++;
                for (int k = 0; k < 3; k++) a.c[k] += f.c[k][j];
            }
        for (int i = 0; i < n; i++) {
            size[i] = (float)std::max(1., acc[i].n);
            if (!acc[i].n) continue;
            s[i].x = std::min((float)(acc[i].x / acc[i].w), f.cw); s[i].y = std::min((float)(acc[i].y / acc[i].w), f.ch);
            s[i].area = f.area[f.at(s[i].x, s[i].y)];
            for (int k = 0; k < 3; k++) s[i].c[k] = (float)(acc[i].c[k] / acc[i].n);
        }
    }

    Cells r;
    float strength = .8f / (float)M_PI;
    for (int attempt = 0; attempt < 14; attempt++, strength = attempt > 7 ? 0 : strength * .8f) {
        std::vector<float> w;
        for (float a : size) w.push_back(a * strength);
        jitter(attempt ? .03f : .002f);
        if (powerDiagram(s, w, f.cw, f.ch, attempt < 9 ? .25 : 0, r)) break;
        r = {};
    }
    for (auto& c : r.cells) {
        double x = 0, y = 0;
        for (int v : c) { x += r.v[v].x; y += r.v[v].y; }
        r.area.push_back(f.area[f.at((float)(x / c.size()), (float)(y / c.size()))]);
    }
    return r;
}

static std::vector<Tile> polygons(const Context& c, const Field& f, int variant, const Tick& tick) {
    Cells m = planCells(f, c.s.tiles, variant);
    if (m.cells.empty()) return layoutGrid(c);
    if (!tick(.3f)) return {};
    Outliner o(f, m, c.s.variation);
    if (!o.run([&](float p) { return tick(.3f + .7f * p); })) return {};

    std::vector<Tile> r;
    for (auto& cell : m.cells) {
        Tile t{};
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
        for (int v : cell) {
            const auto& p = m.v[v];
            Pt q{p.walls & 1 && p.x > 0 ? (float)c.target.w : (float)p.x * f.k, p.walls & 2 && p.y > 0 ? (float)c.target.h : (float)p.y * f.k};
            t.poly.push_back(q);
            x0 = std::min(x0, q.x); x1 = std::max(x1, q.x); y0 = std::min(y0, q.y); y1 = std::max(y1, q.y);
        }
        // The rectangle stays upright so that photos tilt by no more than the user allows.
        const float margin = 1e-3f * (x1 - x0 + y1 - y0);
        t.w = x1 - x0 + margin; t.h = y1 - y0 + margin;
        t.w = std::max(t.w, t.h / 2.05f); t.h = std::max(t.h, t.w / 2.05f);
        t.cx = (x0 + x1) / 2; t.cy = (y0 + y1) / 2;
        r.push_back(std::move(t));
    }
    return r;
}

Layouts layoutPolygons(const Context& c, int n) {
    const Field f(c, std::clamp(c.s.tiles * 400, 30000, 110000), 2);
    return planAtOnce(c, n, 0, [&](int variant, const Tick& tick) { return polygons(c, f, variant, tick); });
}

}  // namespace mosaic
