#include <queue>
#include "descriptor.h"
#include "segments.h"

namespace mosaic {

Planes::Planes(int width, int height) : w(width), h(height) { for (auto& p : c) p.resize((size_t)w * h); }

Planes::Planes(const Image& im) : Planes(im.w, im.h) {
    if (!w) return;
    for (size_t i = 0; i < c[0].size(); i++) c[0][i] = im.y[0].d[i];
    for (int k = 1; k < 3; k++) {
        // Half the resolution: 3/4 of the closest value, 1/4 of the next one.
        const Image::Plane& p = k == 1 ? im.cb[0] : im.cr[0];
        for (int y = 0; y < h; y++) {
            const uint8_t *a = p.d + (size_t)(y / 2) * p.w, *b = p.d + (size_t)std::clamp(y & 1 ? y / 2 + 1 : y / 2 - 1, 0, p.h - 1) * p.w;
            for (int x = 0; x < w; x++) {
                const int i = x / 2, j = std::clamp(x & 1 ? i + 1 : i - 1, 0, p.w - 1);
                c[k][(size_t)y * w + x] = CHROMA * ((float)(9 * a[i] + 3 * (a[j] + b[i]) + b[j]) / 16.f - 128);
            }
        }
    }
}

namespace {

constexpr float CLEAR = 24;  // contrast that makes an outline clear, more doesn't make it better

// Small areas of similar colour (SLIC). Returns their number.
int superpixels(const Planes& s, int wanted, const uint8_t* part, std::vector<int>& label) {
    const int W = s.w, H = s.h, P = W * H;
    const float step = std::sqrt((float)P / wanted), reach = step * 1.2f, strict = 64 / (step * step);
    const int gx = std::max(1, (int)std::lround(W / step)), gy = std::max(1, (int)std::lround(H / step)), n = gx * gy;
    struct Centre { float x, y, c[3]; };
    std::vector<Centre> centres(n);
    for (int j = 0; j < gy; j++)
        for (int i = 0; i < gx; i++) {
            const int x = (int)((i + .5f) * W / gx), y = (int)((j + .5f) * H / gy);
            const size_t p = (size_t)y * W + x;
            centres[j * gx + i] = {(float)x, (float)y, {s.c[0][p], s.c[1][p], s.c[2][p]}};
        }
    std::vector<int> own(P, 0);
    std::vector<float> dist(P), across(W);
    for (int round = 0; round < 5; round++) {
        std::fill(dist.begin(), dist.end(), 1e30f);
        for (int k = 0; k < n; k++) {
            const Centre c = centres[k];
            const int x0 = std::max(0, (int)(c.x - reach)), x1 = std::min(W, (int)(c.x + reach) + 1);
            const int y0 = std::max(0, (int)(c.y - reach)), y1 = std::min(H, (int)(c.y + reach) + 1), len = x1 - x0;
            for (int i = 0; i < len; i++) across[i] = strict * ((float)(x0 + i) - c.x) * ((float)(x0 + i) - c.x);
            for (int y = y0; y < y1; y++) {
                const size_t p = (size_t)y * W + x0;
                const float *a = &s.c[0][p], *b = &s.c[1][p], *d = &s.c[2][p], down = strict * ((float)y - c.y) * ((float)y - c.y);
                float* best = &dist[p];
                int* mine = &own[p];
                for (int i = 0; i < len; i++) {
                    const float u = a[i] - c.c[0], v = b[i] - c.c[1], w = d[i] - c.c[2], e = u * u + v * v + w * w + down + across[i];
                    mine[i] = e < best[i] ? k : mine[i];
                    best[i] = e < best[i] ? e : best[i];
                }
            }
        }
        std::vector<Centre> sum(n, Centre{});
        std::vector<int> count(n);
        for (int p = 0; p < P; p++) {
            Centre& c = sum[own[p]];
            count[own[p]]++; c.x += (float)(p % W); c.y += (float)(p / W);
            for (int q = 0; q < 3; q++) c.c[q] += s.c[q][p];
        }
        for (int k = 0; k < n; k++) if (count[k]) {
            const float f = 1.f / (float)count[k];
            centres[k] = {sum[k].x * f, sum[k].y * f, {sum[k].c[0] * f, sum[k].c[1] * f, sum[k].c[2] * f}};
        }
    }
    // Only connected pixels stay together, crumbs join a neighbour.
    label.assign(P, -1);
    std::vector<int> size, first, area;
    std::vector<int> to;  // where a crumb went
    for (int p = 0; p < P; p++) {
        if (label[p] >= 0) continue;
        const int id = (int)size.size(), before = p % W ? label[p - 1] : p >= W ? label[p - W] : -1;
        area.assign(1, p);
        label[p] = id;
        for (size_t i = 0; i < area.size(); i++) {
            const int q = area[i], x = q % W;
            for (int o : {x ? q - 1 : -1, x + 1 < W ? q + 1 : -1, q - W, q + W < P ? q + W : -1})
                if (o >= 0 && label[o] < 0 && own[o] == own[p] && (!part || part[o] == part[p])) { label[o] = id; area.push_back(o); }
        }
        size.push_back((int)area.size()); first.push_back(p);
        int host = before;
        while (host >= 0 && to[host] != host) host = to[host];
        const bool crumb = (float)area.size() < step * step / 5 && host >= 0 && (!part || part[first[host]] == part[p]);
        to.push_back(crumb ? host : id);
    }
    int names = 0;
    std::vector<int> name(size.size());
    for (size_t i = 0; i < size.size(); i++) name[i] = to[i] == (int)i ? names++ : name[to[i]];
    for (int& l : label) l = name[l];
    return names;
}

}  // namespace

SegmentTree segmentTree(const Planes& s, int wanted, float largest, const uint8_t* part) {
    const int W = s.w, H = s.h, P = W * H;
    SegmentTree t;
    t.w = W; t.h = H;
    std::vector<int> label;
    const int n = superpixels(s, wanted, part, label);
    auto& nodes = t.nodes;
    nodes.resize(n);
    nodes.reserve(2 * n);

    struct Border { int to; float length, contrast, clear; };  // the last two are sums along the border
    struct Sums { std::vector<Border> borders; float edge = 0, length = 0, contrast = 0, clear = 0, inner = 0, innerContrast = 0; };
    std::vector<Sums> sums(2 * n);
    for (int p = 0; p < P; p++) {
        SegmentTree::Node& a = nodes[label[p]];
        a.area++; a.part = part ? part[p] : 0;
        for (int c = 0; c < 3; c++) a.c[c] += s.c[c][p];
        sums[label[p]].edge += (float)((p % W == 0) + (p % W == W - 1) + (p < W) + (p >= P - W));
    }
    for (auto& a : nodes) for (float& c : a.c) c /= a.area;
    auto apart = [](const float* a, const float* b) { return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]); };
    auto at = [](std::vector<Border>& v, int to) -> Border& {
        for (auto& b : v) if (b.to == to) return b;
        v.push_back({to, 0, 0, 0});
        return v.back();
    };
    for (int p = 0; p < P; p++)
        for (int q : {p % W + 1 < W ? p + 1 : p, p + W < P ? p + W : p})
            if (label[p] != label[q]) { at(sums[label[p]].borders, label[q]).length++; at(sums[label[q]].borders, label[p]).length++; }
    for (int i = 0; i < n; i++)
        for (auto& b : sums[i].borders) {
            const float v = std::sqrt(apart(nodes[i].c, nodes[b.to].c));
            b.contrast = b.length * v; b.clear = b.length * std::min(v, CLEAR);
            sums[i].length += b.length; sums[i].contrast += b.contrast; sums[i].clear += b.clear;
        }

    // The two neighbours that go together best are joined first: similar in colour, no clear line between them, small,
    // and compact together.
    struct Pair { float cost; int a, b; bool operator<(const Pair& o) const { return cost > o.cost; } };
    std::priority_queue<Pair> queue;
    auto offer = [&](int i, int j, const Border& b) {
        const auto &x = nodes[i], &y = nodes[j];
        if (x.part != y.part || x.area + y.area > largest * (float)P * 1.0001f) return;
        const float line = b.contrast / b.length, size = x.area * y.area / (x.area + y.area);
        const float round = sums[i].length + sums[j].length - 2 * b.length + .5f * (sums[i].edge + sums[j].edge);
        const float shape = round * round / (12.566f * (x.area + y.area));
        queue.push({(.5f * apart(x.c, y.c) + .5f * line * line + 30) * size * std::pow(std::max(1.f, shape), .6f), i, j});
    };
    std::vector<char> gone(2 * n);
    for (int i = 0; i < n; i++) for (auto& b : sums[i].borders) if (i < b.to) offer(i, b.to, b);
    while (!queue.empty()) {
        const Pair l = queue.top();
        queue.pop();
        if (gone[l.a] || gone[l.b]) continue;
        const int id = (int)nodes.size();
        SegmentTree::Node z;
        auto &a = nodes[l.a], &b = nodes[l.b];
        Sums &x = sums[l.a], &y = sums[l.b], &u = sums[id];
        gone[l.a] = gone[l.b] = 1;
        a.parent = b.parent = id;
        z.left = l.a; z.right = l.b; z.part = a.part; z.area = a.area + b.area;
        const float f = a.area / z.area, g = b.area / z.area;
        for (int c = 0; c < 3; c++) z.c[c] = f * a.c[c] + g * b.c[c];
        const Border shared = at(x.borders, l.b);
        const float line = shared.contrast / shared.length;
        z.split = std::sqrt(.5f * apart(a.c, b.c) + .5f * line * line);
        u.edge = x.edge + y.edge; u.length = x.length + y.length - 2 * shared.length;
        u.contrast = x.contrast + y.contrast - 2 * shared.contrast; u.clear = x.clear + y.clear - 2 * shared.clear;
        u.inner = x.inner + y.inner + shared.length; u.innerContrast = x.innerContrast + y.innerContrast + shared.contrast;
        for (Sums* side : {&x, &y})
            for (auto& o : side->borders) {
                if (o.to == l.a || o.to == l.b) continue;
                Border& w = at(u.borders, o.to);
                w.length += o.length; w.contrast += o.contrast; w.clear += o.clear;
            }
        for (auto& o : u.borders) {
            auto& v = sums[o.to].borders;
            v.erase(std::remove_if(v.begin(), v.end(), [&](const Border& e) { return e.to == l.a || e.to == l.b; }), v.end());
            v.push_back({id, o.length, o.contrast, o.clear});
        }
        x.borders = {}; y.borders = {};
        nodes.push_back(z);
        for (auto& o : u.borders) offer(id, o.to, o);
    }
    for (size_t i = 0; i < nodes.size(); i++) {
        nodes[i].outline = sums[i].length;
        nodes[i].contrast = sums[i].length > 0 ? sums[i].clear / sums[i].length : 0;
        nodes[i].inside = sums[i].inner > 0 ? sums[i].innerContrast / sums[i].inner : 0;
    }

    // Superpixels are numbered so that every node is a range.
    std::vector<int> ranks(n);
    int next = 0;
    std::vector<int> open;
    for (size_t r = 0; r < nodes.size(); r++) {
        if (nodes[r].parent >= 0) continue;
        open.assign(1, (int)r);
        while (!open.empty()) {
            const int i = open.back();
            open.pop_back();
            nodes[i].from = next;
            if (nodes[i].left < 0) ranks[i] = next++;
            else { open.push_back(nodes[i].right); open.push_back(nodes[i].left); }
        }
    }
    for (int i = 0; i < (int)nodes.size(); i++) nodes[i].to = nodes[i].left < 0 ? nodes[i].from + 1 : std::max(nodes[nodes[i].left].to, nodes[nodes[i].right].to);
    t.rank.resize(P);
    for (int p = 0; p < P; p++) t.rank[p] = ranks[label[p]];
    t.measure(s);
    return t;
}

void SegmentTree::measure(const Planes& s) {
    std::vector<Node*> leaf;
    for (Node& a : nodes) if (a.left < 0) { if ((size_t)a.from >= leaf.size()) leaf.resize(a.from + 1); leaf[a.from] = &a; }
    for (Node* a : leaf) { a->area = a->x = a->y = a->xx = a->yy = a->xy = 0; for (float& c : a->c) c = 0; }
    for (size_t p = 0; p < rank.size(); p++) {
        Node& a = *leaf[rank[p]];
        a.area++; a.x += (float)(p % w) + .5f; a.y += (float)(p / w) + .5f;
        for (int c = 0; c < 3; c++) a.c[c] += s.c[c][p];
    }
    for (Node* a : leaf) { const float f = 1 / std::max(1.f, a->area); a->x *= f; a->y *= f; for (float& c : a->c) c *= f; }
    for (size_t p = 0; p < rank.size(); p++) {
        Node& a = *leaf[rank[p]];
        const float x = (float)(p % w) + .5f - a.x, y = (float)(p / w) + .5f - a.y;
        a.xx += x * x; a.yy += y * y; a.xy += x * y;
    }
    for (Node& z : nodes) {
        if (z.left < 0) continue;
        const Node &a = nodes[z.left], &b = nodes[z.right];
        z.area = a.area + b.area;
        const float f = a.area / std::max(1.f, z.area), g = 1 - f, dx = a.x - b.x, dy = a.y - b.y, m = f * b.area;
        z.x = f * a.x + g * b.x; z.y = f * a.y + g * b.y;
        z.xx = a.xx + b.xx + m * dx * dx; z.yy = a.yy + b.yy + m * dy * dy; z.xy = a.xy + b.xy + m * dx * dy;
        for (int c = 0; c < 3; c++) z.c[c] = f * a.c[c] + g * b.c[c];
    }
}

std::vector<int> findZones(SegmentTree& t, const Planes& s, float strong, float smallest) {
    const int W = t.w, H = t.h, P = W * H;
    const auto& nodes = t.nodes;
    std::vector<const SegmentTree::Node*> leaf;
    std::vector<char> lines(nodes.size());
    std::vector<int> top(nodes.size()), zone;
    for (size_t i = 0; i < nodes.size(); i++) {
        const auto& a = nodes[i];
        if (a.left < 0) { if ((size_t)a.from >= leaf.size()) { leaf.resize(a.from + 1); zone.resize(a.from + 1); } leaf[a.from] = &a; continue; }
        lines[i] = lines[a.left] || lines[a.right] || (a.split >= strong && std::min(nodes[a.left].area, nodes[a.right].area) >= smallest);
    }
    int count = 0;
    for (int i = (int)nodes.size() - 1; i >= 0; i--) {
        const auto& a = nodes[i];
        top[i] = a.parent >= 0 && !lines[a.parent] ? top[a.parent] : count++;
        if (a.left < 0) zone[a.from] = top[i];
    }
    // The tree may have joined two halves of an area with different neighbours first. Zones without a clear line
    // between them belong together.
    struct Border { float length = 0, contrast = 0; };
    std::unordered_map<int, Border> borders;
    for (int p = 0; p < P; p++)
        for (int q : {p % W + 1 < W ? p + 1 : p, p + W < P ? p + W : p}) {
            const int a = zone[t.rank[p]], b = zone[t.rank[q]];
            if (a == b) continue;
            Border& o = borders[std::min(a, b) * count + std::max(a, b)];
            float d = 0;
            for (int c = 0; c < 3; c++) d += (leaf[t.rank[p]]->c[c] - leaf[t.rank[q]]->c[c]) * (leaf[t.rank[p]]->c[c] - leaf[t.rank[q]]->c[c]);
            o.length++; o.contrast += std::sqrt(d);
        }
    std::vector<int> joined(count);
    for (int i = 0; i < count; i++) joined[i] = i;
    for (;;) {
        int best = -1;
        float least = strong * .5f;
        for (auto& [k, o] : borders) { const float v = o.contrast / o.length; if (v < least || (v == least && k < best)) { least = v; best = k; } }
        if (best < 0) break;
        const int to = best / count, from = best % count;
        for (int& j : joined) if (j == from) j = to;
        std::unordered_map<int, Border> next;
        for (auto& [k, o] : borders) {
            int a = k / count, b = k % count;
            if (a == from) a = to;
            if (b == from) b = to;
            if (a == b) continue;
            Border& n = next[std::min(a, b) * count + std::max(a, b)];
            n.length += o.length; n.contrast += o.contrast;
        }
        borders.swap(next);
    }
    for (int& z : zone) z = joined[z];

    // Every pixel near a border goes where its colour and its neighbours are.
    constexpr int R = 4;
    for (int round = 0; round < 6; round++) {
        std::vector<std::pair<int, int>> moves;
        for (int p = 0; p < P; p++) {
            const int x = p % W, y = p / W, mine = zone[t.rank[p]];
            if ((x == 0 || zone[t.rank[p - 1]] == mine) && (x + 1 == W || zone[t.rank[p + 1]] == mine) && (y == 0 || zone[t.rank[p - W]] == mine) &&
                (y + 1 == H || zone[t.rank[p + W]] == mine)) continue;
            struct Side { int zone, rank; float n, near, c[3]; } side[8];
            int sides = 0;
            for (int v = std::max(0, y - R); v <= std::min(H - 1, y + R); v++)
                for (int u = std::max(0, x - R); u <= std::min(W - 1, x + R); u++) {
                    const int q = v * W + u, z = zone[t.rank[q]], d = std::abs(u - x) + std::abs(v - y);
                    int k = 0;
                    while (k < sides && side[k].zone != z) k++;
                    if (k == sides) { if (sides == 8) continue; side[sides++] = {z, -1, 0, 0, {}}; }
                    if (d == 1 && side[k].rank < 0) side[k].rank = t.rank[q];
                    if (d == 0) continue;
                    side[k].n++; side[k].near += std::max(std::abs(u - x), std::abs(v - y)) <= 2;
                    for (int c = 0; c < 3; c++) side[k].c[c] += s.c[c][q];
                }
            int best = -1;
            float least = 1e30f;
            for (int k = 0; k < sides; k++) {
                if (side[k].zone != mine && side[k].rank < 0) continue;
                float d = 0;
                for (int c = 0; c < 3; c++) { const float e = side[k].c[c] / std::max(1.f, side[k].n) - s.c[c][p]; d += e * e; }
                d = std::min(d, 900.f) + 60 * (24 - side[k].near) - (side[k].zone == mine ? 1.f : 0.f);
                if (d < least) { least = d; best = k; }
            }
            if (best >= 0 && side[best].zone != mine) moves.push_back({p, side[best].rank});
        }
        for (auto& [p, r] : moves) t.rank[p] = r;
        if (moves.empty()) break;
    }
    t.measure(s);
    return zone;
}

std::vector<Pt> traceOutline(int w, int h, int x, int y, const std::function<bool(size_t)>& inside) {
    auto in = [&](int i, int j) { return i >= 0 && j >= 0 && i < w && j < h && inside((size_t)j * w + i); };
    std::vector<Pt> r;
    const int x0 = x, y0 = y;
    int dx = 1, dy = 0;  // the area is on the right
    do {
        r.push_back({(float)x, (float)y});
        x += dx; y += dy;
        const int rx = x + (dx - dy - 1) / 2, ry = y + (dx + dy - 1) / 2, lx = x + (dx + dy - 1) / 2, ly = y + (dy - dx - 1) / 2;
        const int ox = dx;
        if (!in(rx, ry)) { dx = -dy; dy = ox; }
        else if (in(lx, ly)) { dx = dy; dy = -ox; }
    } while ((x != x0 || y != y0 || dx != 1) && r.size() < (size_t)4 * w * h);
    return r;
}

std::vector<Pt> traceRegion(int w, int h, const std::function<bool(size_t)>& inside, float margin, float tolerance) {
    std::vector<Pt> r;
    std::vector<uint8_t> done((size_t)w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const size_t p = (size_t)y * w + x;
            if (done[p] || !inside(p) || (y && inside(p - w))) continue;
            std::vector<Pt> o = traceOutline(w, h, x, y, inside);
            for (size_t i = 0; i < o.size(); i++) if (o[(i + 1) % o.size()].x > o[i].x) done[(size_t)o[i].y * w + (size_t)o[i].x] = 1;
            if (o.size() < 12) continue;
            o = smoothOutline(o, 5);
            std::vector<Pt> grown(o.size());
            for (size_t i = 0; i < o.size(); i++) {
                const Pt a = o[(i + o.size() - 2) % o.size()], b = o[(i + 2) % o.size()];
                const float dx = b.x - a.x, dy = b.y - a.y, k = margin / std::max(.1f, std::hypot(dx, dy));
                grown[i] = {o[i].x + dy * k, o[i].y - dx * k};
            }
            o = simplifyOutline(grown, tolerance);
            const bool more = !r.empty();
            r.insert(r.end(), o.begin(), o.end());
            if (more) { r.push_back(o[0]); r.push_back(r[0]); } else r.push_back(o[0]);
        }
    return r;
}

std::vector<Pt> smoothOutline(const std::vector<Pt>& steps, int rounds) {
    const size_t n = steps.size();
    std::vector<Pt> p(n), q(n);
    for (size_t i = 0; i < n; i++) p[i] = {(steps[i].x + steps[(i + 1) % n].x) / 2, (steps[i].y + steps[(i + 1) % n].y) / 2};
    for (int k = 0; k < rounds; k++) {
        for (size_t i = 0; i < n; i++) {
            const Pt &a = p[(i + n - 1) % n], &b = p[i], &c = p[(i + 1) % n];
            q[i] = {(a.x + 2 * b.x + c.x) / 4, (a.y + 2 * b.y + c.y) / 4};
        }
        p.swap(q);
    }
    return p;
}

std::vector<Pt> simplifyOutline(const std::vector<Pt>& p, float tolerance) {
    const size_t n = p.size();
    if (n < 4) return p;
    // Douglas-Peucker, from the first point and the one farthest away from it.
    size_t far = 0;
    float most = -1;
    for (size_t i = 0; i < n; i++) { const float d = std::hypot(p[i].x - p[0].x, p[i].y - p[0].y); if (d > most) { most = d; far = i; } }
    std::vector<char> keep(n);
    keep[0] = keep[far] = 1;
    std::vector<std::pair<size_t, size_t>> open{{0, far}, {far, n}};
    while (!open.empty()) {
        const auto [a, b] = open.back();
        open.pop_back();
        const Pt u = p[a], v = p[b % n];
        const float ex = v.x - u.x, ey = v.y - u.y, len = std::max(1e-6f, std::hypot(ex, ey));
        size_t at = a;
        float d = tolerance;
        for (size_t i = a + 1; i < b; i++) { const float e = std::fabs((p[i].x - u.x) * ey - (p[i].y - u.y) * ex) / len; if (e > d) { d = e; at = i; } }
        if (at != a) { keep[at] = 1; open.push_back({a, at}); open.push_back({at, b}); }
    }
    std::vector<Pt> r;
    for (size_t i = 0; i < n; i++) if (keep[i]) r.push_back(p[i]);
    return r;
}

}  // namespace mosaic
