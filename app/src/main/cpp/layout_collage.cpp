#include <random>
#include "layout.h"

namespace mosaic {

namespace {

const float ASPECTS[] = {1.5f, 4 / 3.f, 1.f, 3 / 4.f, 1 / 1.5f};

struct Card { float x, y, w, h, angle, area, lean; };

// Improves a pile of cards by small moves. Cards are ordered bottom to top. The error is the colour variance of the
// visible part of each card, so visible sides settle on contrast lines. No move may uncover any of the canvas.
class Pile {
public:
    Pile(const Field& f, std::vector<Card>& cards, float maxTilt)
        : f_(f), cards_(cards), tilt_(maxTilt), px_(f.area.size()), sums_(cards.size()), delta_(cards.size()) {
        for (size_t i = 0; i < cards.size(); i++) {
            const Shape s(cards[i]);
            each(s, s, [&](size_t p, float x, float y) { if (int m = s.test(x, y)) px_[p].push_back((int)i * 2 + (m == 2)); });
        }
        for (size_t p = 0; p < px_.size(); p++) {
            std::sort(px_[p].begin(), px_[p].end());
            if (!px_[p].empty()) change(sums_[px_[p].back() / 2], p, 1);
        }
    }

    bool run(const Tick& tick) {
        std::minstd_rand rnd(11);
        auto uniform = [&] { return (rnd() % 20001) / 10000.f - 1; };
        const int sweeps = std::min(120, 60 + 3600 / (int)cards_.size());
        for (int s = 0; s < sweeps; s++) {
            const float step = .2f * std::pow(.026f, (float)s / sweeps);
            for (size_t i = 0; i < cards_.size(); i++) {
                for (int k = 0; k < 9; k++) {
                    Card c = cards_[i];
                    const float side = std::sqrt(c.w * c.h), cs = std::cos(c.angle), sn = std::sin(c.angle);
                    auto shift = [&](float u, float v) { c.x += cs * u - sn * v; c.y += sn * u + cs * v; };
                    const float d = step * side * (.3f + .7f * std::fabs(uniform())), sign = rnd() & 1 ? 1.f : -1.f;
                    if (k < 2) shift(sign * d, 0);
                    else if (k < 4) shift(0, sign * d);
                    else if (k < 6) {
                        if (tilt_ <= 0) continue;
                        c.angle = std::clamp(c.angle + 1.5f * step * uniform(), -tilt_, tilt_);
                    } else if (k < 8) {  // resize while one corner stays where it is
                        float q = std::exp(.9f * step * uniform());
                        shift((q - 1) * c.w / 2 * sign, (q - 1) * c.h / 2 * (rnd() & 1 ? 1 : -1));
                        c.w *= q; c.h *= q;
                    } else {
                        if (s & 1) continue;
                        float a = ASPECTS[rnd() % 5];
                        c.w = side * std::sqrt(a); c.h = side / std::sqrt(a);
                    }
                    attempt((int)i, c);
                }
            }
            if (!tick((s + 1.f) / sweeps)) return false;
        }
        return true;
    }

    double seen(int i) const { return sums_[i].n / (cards_[i].w * cards_[i].h); }  // visible share

private:
    struct Sums { double n = 0, a = 0, b = 0, c = 0, q = 0; };

    struct Shape {
        float x, y, cs, sn, hw, hh, ex, ey;
        explicit Shape(const Card& c) : x(c.x), y(c.y), cs(std::cos(c.angle)), sn(std::sin(c.angle)), hw(c.w / 2), hh(c.h / 2),
            ex(std::fabs(cs) * hw + std::fabs(sn) * hh), ey(std::fabs(sn) * hw + std::fabs(cs) * hh) {}
        // 0 outside, 1 centre covered, 2 the whole pixel covered
        int test(float px, float py) const {
            float a = px - x, b = py - y, u = std::fabs(cs * a + sn * b), v = std::fabs(cs * b - sn * a);
            if (u >= hw || v >= hh) return 0;
            const float m = (std::fabs(cs) + std::fabs(sn)) / 2 + .01f;
            return u <= hw - m && v <= hh - m ? 2 : 1;
        }
    };

    template <class F> void each(const Shape& a, const Shape& b, F fn) const {
        int x0 = std::max(0, (int)std::min(a.x - a.ex, b.x - b.ex)), x1 = std::min(f_.w - 1, (int)std::max(a.x + a.ex, b.x + b.ex));
        int y0 = std::max(0, (int)std::min(a.y - a.ey, b.y - b.ey)), y1 = std::min(f_.h - 1, (int)std::max(a.y + a.ey, b.y + b.ey));
        // The last column and row stick out of the canvas. What counts is the part that belongs to it.
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) fn((size_t)y * f_.w + x, std::min(x + .5f, f_.cw), std::min(y + .5f, f_.ch));
    }

    void change(Sums& s, size_t p, int sign) const {
        double a = f_.c[0][p], b = f_.c[1][p], c = f_.c[2][p];
        s.n += sign; s.a += sign * a; s.b += sign * b; s.c += sign * c; s.q += sign * (a * a + b * b + c * c);
    }

    double energy(const Card& c, const Sums& s) const {
        double colour = s.n > .5 ? s.q - (s.a * s.a + s.b * s.b + s.c * s.c) / s.n : 0;
        double area = c.w * c.h, size = std::log(area / c.area), seen = s.n / area;
        double hidden = std::max(0., .72 - seen), buried = std::max(0., .45 - seen);
        double lean = (c.angle - c.lean) / .3;
        return std::max(0., colour) + c.area * (1500 * hidden * hidden + 20000 * buried * buried + 250 * size * size + 25 * lean * lean);
    }

    void attempt(int i, const Card& next) {
        const Shape was(cards_[i]), now(next);
        touched_.clear(); edits_.clear();
        auto give = [&](int t, size_t p, int sign) {
            if (delta_[t].n == 0 && std::find(touched_.begin(), touched_.end(), t) == touched_.end()) touched_.push_back(t);
            change(delta_[t], p, sign);
        };
        bool ok = true;
        each(was, now, [&](size_t p, float x, float y) {
            if (!ok) return;
            int a = was.test(x, y), b = now.test(x, y);
            if (a == b) return;
            edits_.push_back({p, b});
            const auto& list = px_[p];
            if (a == 2) {
                bool covered = false;
                for (int e : list) covered |= (e & 1) && e / 2 != i;
                if (!covered) { ok = false; return; }
            }
            if ((a > 0) == (b > 0)) return;
            int top = -1;  // the highest other card
            for (int e : list) if (e / 2 != i) top = std::max(top, e / 2);
            if (top > i) return;
            give(i, p, a ? -1 : 1);
            if (top >= 0) give(top, p, a ? 1 : -1);
        });
        auto plus = [](Sums s, const Sums& d) { s.n += d.n; s.a += d.a; s.b += d.b; s.c += d.c; s.q += d.q; return s; };
        if (ok) {
            double e = energy(next, plus(sums_[i], delta_[i])) - energy(cards_[i], sums_[i]);
            for (int t : touched_) {
                if (t != i) e += energy(cards_[t], plus(sums_[t], delta_[t])) - energy(cards_[t], sums_[t]);
                const Card& k = t == i ? next : cards_[t];
                if (delta_[t].n < 0 && sums_[t].n + delta_[t].n < .35 * k.w * k.h) e += 1e30;  // would bury a photo
            }
            ok = e < -1e-6;
        }
        if (ok) {
            for (auto& e : edits_) {
                auto& list = px_[e.first];
                list.erase(std::remove_if(list.begin(), list.end(), [&](int v) { return v / 2 == i; }), list.end());
                if (e.second) list.push_back(i * 2 + (e.second == 2));
            }
            for (int t : touched_) sums_[t] = plus(sums_[t], delta_[t]);
            cards_[i] = next;
        }
        for (int t : touched_) delta_[t] = {};
    }

    const Field& f_;
    std::vector<Card>& cards_;
    float tilt_;
    std::vector<std::vector<int>> px_;  // cards on each pixel: index * 2 + (covers the whole pixel)
    std::vector<Sums> sums_, delta_;
    std::vector<int> touched_;
    std::vector<std::pair<size_t, int>> edits_;
};

// Direction of the contrast lines around a point, folded into -45..45 degrees, and how clear it is (0..1).
float lineAngle(const Field& f, float cx, float cy, float r, float& clarity) {
    double c4 = 0, s4 = 0, sum = 1e-3, strong = 0;
    int n = 0;
    for (int y = std::max(1, (int)(cy - r)); y < std::min(f.h - 1, (int)(cy + r)); y++)
        for (int x = std::max(1, (int)(cx - r)); x < std::min(f.w - 1, (int)(cx + r)); x++) {
            const float* p = &f.c[0][(size_t)y * f.w + x];
            double gx = p[1] - p[-1], gy = p[f.w] - p[-f.w], m = gx * gx + gy * gy, a = 4 * std::atan2(gy, gx);
            c4 += m * std::cos(a); s4 += m * std::sin(a); sum += m; n++;
        }
    strong = std::min(1., sum / std::max(1, n) / 150);
    clarity = (float)(std::hypot(c4, s4) / sum * strong);
    return (float)(std::atan2(s4, c4) / 4);
}

std::vector<Tile> collage(const Context& c, const Field& f, int variant, const Tick& tick) {
    const Cells m = planCells(f, c.s.tiles, variant);
    if (m.cells.empty()) return layoutGrid(c);
    if (!tick(.3f)) return {};

    const float maxTilt = c.s.maxTilt * (float)M_PI / 180;
    std::minstd_rand rnd(5 + variant);
    std::vector<Card> cards;
    for (size_t i = 0; i < m.cells.size(); i++) {
        double x = 0, y = 0;
        for (int v : m.cells[i]) { x += m.v[v].x; y += m.v[v].y; }
        x /= m.cells[i].size(); y /= m.cells[i].size();
        float r = std::sqrt(m.area[i]), clarity, line = lineAngle(f, (float)x, (float)y, r * .7f, clarity);
        float random = maxTilt * ((rnd() % 2001) / 1000.f - 1);
        // Diagonal lines beyond the allowed tilt can't be followed anyway.
        Card k{0, 0, 0, 0, clarity > .25f && std::fabs(line) <= maxTilt ? line : random, 0, 0};
        k.lean = k.angle;
        float cs = std::cos(k.angle), sn = std::sin(k.angle), u0 = 1e30f, v0 = 1e30f, u1 = -1e30f, v1 = -1e30f;
        for (int v : m.cells[i]) {
            float a = (float)(m.v[v].x * cs + m.v[v].y * sn), b = (float)(m.v[v].y * cs - m.v[v].x * sn);
            u0 = std::min(u0, a); u1 = std::max(u1, a); v0 = std::min(v0, b); v1 = std::max(v1, b);
        }
        // Smallest photo shape around the cell, with a little chance for variety.
        const float w = u1 - u0 + 1.5f, h = v1 - v0 + 1.5f;
        float least = 1e30f;
        for (float a : ASPECTS) {
            float tw = std::max(w, h * a), area = tw * tw / a, score = area * (a == 1 ? 1.12f : 1.f) * (1 + (rnd() % 100) * .0015f);
            if (score < least) { least = score; k.w = tw; k.h = tw / a; k.area = area; }
        }
        float u = (u0 + u1) / 2, v = (v0 + v1) / 2;
        k.x = cs * u - sn * v; k.y = sn * u + cs * v;
        k.area = std::min(k.w * k.h, 1.45f * m.area[i]);
        cards.push_back(k);
    }
    // Small and important ones on top.
    std::vector<std::pair<float, Card>> order;
    for (auto& k : cards) order.push_back({k.w * k.h / importance(c, k.x * f.k, k.y * f.k) * (1 + (rnd() % 100) * .004f), k});
    std::stable_sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < cards.size(); i++) cards[i] = order[i].second;

    // Small moves can't dig out a card that starts almost buried, so lift the worst ones while that helps.
    auto mostHidden = [&](double& share) {
        const Pile p(f, cards, maxTilt);
        int k = 0;
        for (size_t i = 1; i < cards.size(); i++) if (p.seen((int)i) < p.seen(k)) k = (int)i;
        share = p.seen(k);
        return k;
    };
    double share;
    int hidden = mostHidden(share);
    for (int round = 0; round < 15 && share < .35; round++) {
        const std::vector<Card> before = cards;
        const double was = share;
        std::rotate(cards.begin() + hidden, cards.begin() + hidden + 1, cards.end());
        hidden = mostHidden(share);
        if (share < was) { cards = before; break; }
    }

    Pile pile(f, cards, maxTilt);
    if (!pile.run([&](float p) { return tick(.3f + .7f * p); })) return {};

    std::vector<Tile> r;
    for (size_t i = 0; i < cards.size(); i++) {
        const Card& k = cards[i];
        Tile t{};
        t.cx = k.x * f.k; t.cy = k.y * f.k; t.w = k.w * f.k; t.h = k.h * f.k; t.angle = k.angle; t.z = (int)i;
        r.push_back(std::move(t));
    }
    constexpr int N = Tile::MASK_N;
    for (size_t i = 0; i < r.size(); i++) {
        Tile& t = r[i];
        t.mask.assign(N * N, 1);
        const float cs = std::cos(t.angle), sn = std::sin(t.angle), reach = std::hypot(t.w, t.h) / 2;
        for (size_t o = i + 1; o < r.size(); o++) {
            const Tile& q = r[o];
            if (std::hypot(q.cx - t.cx, q.cy - t.cy) > reach + std::hypot(q.w, q.h) / 2) continue;
            const float qc = std::cos(q.angle), qs = std::sin(q.angle);
            for (int j = 0; j < N; j++)
                for (int l = 0; l < N; l++) {
                    float a = ((l + .5f) / N - .5f) * t.w, b = ((j + .5f) / N - .5f) * t.h;
                    float x = t.cx + cs * a - sn * b - q.cx, y = t.cy + sn * a + cs * b - q.cy;
                    if (std::fabs(qc * x + qs * y) < q.w / 2 && std::fabs(qc * y - qs * x) < q.h / 2) t.mask[j * N + l] = 0;
                }
        }
    }
    return r;
}

}  // namespace

Layouts layoutCollage(const Context& c, int n) {
    const Field f(c, std::clamp(c.s.tiles * 220, 8000, 66000), 1);
    return planAtOnce(c, n, 0, [&](int variant, const Tick& tick) { return collage(c, f, variant, tick); });
}

}  // namespace mosaic
