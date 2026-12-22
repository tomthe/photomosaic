#include <cstdio>
#include <numeric>
#include "layout.h"

namespace mosaic {

namespace {

constexpr int FINE = 24;          // samples per side when a placement is judged precisely
constexpr int SCAN_KEEP = 90;     // photos per tile that survive the scan
constexpr int RESULT_KEEP = 24;   // alternatives reported per tile

struct Hit { float d; int photo; Xform x; bool operator<(const Hit& o) const { return d < o.d; } };

// Target side of the precise comparison, prepared once per tile.
struct FineTarget {
    static constexpr int N = FINE, M = FINE / 2;
    float y[N * N], cb[M * M], cr[M * M], gx[N * N], gy[N * N];
    float my[N * N], mc[M * M], mg[N * N];  // masks for luma, chroma and gradients, 0 or 1
    float ny = 0, nc = 0, ng = 0, meanY = 0, meanB = 0, meanR = 0, edge = 0;
    float aspect;

    FineTarget(const Context& c, const Tile& t) : aspect(t.w / t.h) {
        float cs = std::cos(t.angle), sn = std::sin(t.angle);
        sampleGrid(c.target, t.cx, t.cy, cs * t.w, sn * t.w, -sn * t.h, cs * t.h, N, y, cb, cr);
        auto mask = [&](int n, float* m, float& count) {
            for (int j = 0; j < n; j++)
                for (int i = 0; i < n; i++) {
                    bool in = tileVisible(t, (i + .5f) / n - .5f, (j + .5f) / n - .5f, c.target.w, c.target.h);
                    m[j * n + i] = in; count += in;
                }
            if (count < 4) { std::fill(m, m + n * n, 1.f); count = (float)n * n; }
        };
        mask(N, my, ny); mask(M, mc, nc);
        for (int i = 0; i < N * N; i++) meanY += my[i] * y[i];
        for (int i = 0; i < M * M; i++) { meanB += mc[i] * cb[i]; meanR += mc[i] * cr[i]; }
        meanY /= ny; meanB /= nc; meanR /= nc;
        gradient(y, gx, gy);
        // The contrast along a tile's own outline is made by its neighbour, the photo need not show it.
        std::copy(my, my + N * N, mg);
        if (!t.poly.empty() || !t.mask.empty())
            for (int j = 0; j < N; j++)
                for (int i = 0; i < N; i++) {
                    int k = j * N + i;
                    if ((i && !my[k - 1]) || (i < N - 1 && !my[k + 1]) || (j && !my[k - N]) || (j < N - 1 && !my[k + N])) mg[k] = 0;
                }
        for (float g : mg) ng += g;
        if (ng < 4) { std::copy(my, my + N * N, mg); ng = ny; }
        for (int i = 0; i < N * N; i++) edge += mg[i] * (gx[i] * gx[i] + gy[i] * gy[i]);
        edge /= ng;
    }

    static void gradient(const float* v, float* gx, float* gy) {
        std::fill(gx, gx + N * N, 0.f); std::fill(gy, gy + N * N, 0.f);
        for (int j = 1; j < N - 1; j++)
            for (int i = 1; i < N - 1; i++) {
                int k = j * N + i;
                gx[k] = v[k + 1] - v[k - 1]; gy[k] = v[k + N] - v[k - N];
            }
    }
};

float judge(const FineTarget& t, const Image& im, const Xform& x, const Settings& s, Recolor& rc) {
    constexpr int N = FineTarget::N, M = FineTarget::M;
    float y[N * N], cb[M * M], cr[M * M], gx[N * N], gy[N * N];
    float w = x.s * std::sqrt(t.aspect), h = x.s / std::sqrt(t.aspect), c = std::cos(x.theta), q = std::sin(x.theta);
    float ux = c * w, uy = q * w;
    if (x.mirror) { ux = -ux; uy = -uy; }
    sampleGrid(im, x.cx, x.cy, ux, uy, -q * h, c * h, N, y, cb, cr);

    float m = 0, mb = 0, mr = 0, var = 0, cov = 0;
    for (int i = 0; i < N * N; i++) m += t.my[i] * y[i];
    for (int i = 0; i < M * M; i++) { mb += t.mc[i] * cb[i]; mr += t.mc[i] * cr[i]; }
    m /= t.ny; mb /= t.nc; mr /= t.nc;
    for (int i = 0; i < N * N; i++) {
        float d = y[i] - m;
        var += t.my[i] * d * d; cov += t.my[i] * d * (t.y[i] - t.meanY);
    }
    const float r = s.recolor, rangeY = 60 * r, rangeC = 36 * r;
    rc.gain = std::clamp(cov / (var + 1), 1 - .45f * r, 1 + .8f * r);
    rc.meanY = m;
    rc.dy = std::clamp(t.meanY - m, -rangeY, rangeY);
    rc.dcb = std::clamp(t.meanB - mb, -rangeC, rangeC);
    rc.dcr = std::clamp(t.meanR - mr, -rangeC, rangeC);

    float colour = 0, chroma = 0, gd = 0, dot = 0, pp = 0;
    for (int i = 0; i < N * N; i++) {
        float d = (y[i] - m) * rc.gain + m + rc.dy - t.y[i];
        colour += t.my[i] * d * d;
    }
    for (int i = 0; i < M * M; i++) {
        float a = cb[i] + rc.dcb - t.cb[i], b = cr[i] + rc.dcr - t.cr[i];
        chroma += t.mc[i] * (a * a + b * b);
    }
    FineTarget::gradient(y, gx, gy);
    for (int i = 0; i < N * N; i++) {
        float a = gx[i] * rc.gain, b = gy[i] * rc.gain, k = t.mg[i];
        float da = a - t.gx[i], db = b - t.gy[i];
        gd += k * (da * da + db * db); dot += k * (a * t.gx[i] + b * t.gy[i]); pp += k * (a * a + b * b);
    }
    colour /= t.ny; chroma /= t.nc; gd /= t.ng; dot /= t.ng; pp /= t.ng;
    // Contrast-independent agreement of edge position and direction.
    float agree = dot / std::sqrt((pp + 1) * (t.edge + 1));
    float e = s.lines;
    return dullness(var / t.ny, s.lively) + (1 - .6f * e) * (colour + 1.5f * chroma) + e * (gd + 1.5f * t.edge * (1 - agree));
}

void refine(const FineTarget& t, const Image& im, const Settings& s, Candidate& c) {
    float maxTilt = (float)(s.maxTilt * M_PI / 180);
    clampPlacement(c.xf, im.w, im.h, t.aspect, s.zoom);
    c.cost = judge(t, im, c.xf, s, c.rc);
    float move = .09f, zoom = .09f, turn = std::min(maxTilt, .08f);
    for (int it = 0; it < 5; it++) {
        bool better = false;
        for (int k = 0; k < 8; k++) {
            Xform x = c.xf;
            float d = k & 1 ? -1.f : 1.f;
            switch (k >> 1) {
                case 0: x.cx += d * move * x.s; break;
                case 1: x.cy += d * move * x.s; break;
                case 2: x.s *= 1 + d * zoom; break;
                default:
                    if (maxTilt <= 0) continue;
                    x.theta = std::clamp(x.theta + d * turn, -maxTilt, maxTilt);
            }
            clampPlacement(x, im.w, im.h, t.aspect, s.zoom);
            Recolor rc;
            float v = judge(t, im, x, s, rc);
            if (v < c.cost) { c.cost = v; c.xf = x; c.rc = rc; better = true; }
        }
        if (!better || it > 0) { move *= .5f; zoom *= .5f; turn *= .5f; }
    }
}

// Keeps the best placements per tile, at most one per photo.
bool scan(const Context& c, const std::vector<Tile>& tiles, const std::vector<int>& photos, const char* stage,
          std::vector<std::vector<Hit>>& out) {
    const ScanMetric metric(c.s, c.weights);
    std::vector<float> aspects;
    for (auto& t : tiles) aspects.push_back(t.w / t.h);
    AspectClasses classes(aspects);
    size_t nt = tiles.size(), nc = classes.aspects.size();
    std::vector<Desc> td(nt);
    std::vector<std::vector<int>> byClass(nc);
    for (size_t i = 0; i < nt; i++) { td[i] = describeTile(c, tiles[i]); byClass[classes.of(aspects[i])].push_back((int)i); }

    std::vector<std::vector<std::vector<Hit>>> heaps(workerCount());
    bool ok = parallelFor((int)photos.size(), 4, [&](int b, int e, int tid) {
        auto& heap = heaps[tid];
        if (heap.empty()) heap.resize(nt);
        std::vector<Xform> xs;
        std::vector<Desc> ds;
        for (int p = b; p < e; p++) {
            Image im = c.store.image(photos[p]);
            if (!im.w) continue;
            for (size_t k = 0; k < nc; k++) {
                enumeratePlacements(im.w, im.h, classes.aspects[k], c.s.maxTilt, c.s.zoom, true, xs);
                size_t n = xs.size();
                ds.clear();
                for (size_t i = 0; i < n; i++) ds.push_back(describePhoto(c, im, xs[i], classes.aspects[k]));
                if (c.s.mirror)
                    for (size_t i = 0; i < n; i++) {
                        Desc m; mirrorDesc(ds[i], m); ds.push_back(m);
                        // Mirroring x inside the tile turns R(theta) into R(theta) * M.
                        Xform x = xs[i]; x.mirror = true; xs.push_back(x);
                    }
                for (int t : byClass[k]) {
                    auto& h = heap[t];
                    float best = h.size() < SCAN_KEEP ? 1e30f : h.front().d;
                    int which = -1;
                    for (size_t i = 0; i < ds.size(); i++) {
                        float dc = metric.dc(td[t].dc, ds[i].dc);
                        if (dc >= best) continue;
                        float d = metric.full(td[t], ds[i], dc);
                        if (d < best) { best = d; which = (int)i; }
                    }
                    if (which < 0) continue;
                    if (h.size() == SCAN_KEEP) { std::pop_heap(h.begin(), h.end()); h.pop_back(); }
                    h.push_back({best, photos[p], xs[which]});
                    std::push_heap(h.begin(), h.end());
                }
            }
        }
    }, [&](float f) { return c.progress(stage, f); });
    if (!ok) return false;
    out.assign(nt, {});
    for (size_t t = 0; t < nt; t++) {
        for (auto& h : heaps) if (!h.empty()) out[t].insert(out[t].end(), h[t].begin(), h[t].end());
        std::sort(out[t].begin(), out[t].end());
        if (out[t].size() > SCAN_KEEP) out[t].resize(SCAN_KEEP);
    }
    return true;
}

bool match(const Context& c, const std::vector<Tile>& tiles, const std::vector<int>& photos,
           const std::vector<int>& group, const char* scanStage, std::vector<std::vector<Candidate>>& out) {
    std::vector<std::vector<Hit>> hits;
    if (!scan(c, tiles, photos, scanStage, hits)) return false;
    out.assign(tiles.size(), {});
    return parallelFor((int)tiles.size(), 1, [&](int t, int, int) {
        FineTarget ft(c, tiles[t]);
        std::vector<Candidate> all;
        for (auto& h : hits[t]) {
            Candidate cand{h.photo, h.x, {}, 0};
            refine(ft, c.store.image(h.photo), c.s, cand);
            all.push_back(cand);
        }
        std::sort(all.begin(), all.end(), [](auto& a, auto& b) { return a.cost < b.cost; });
        std::unordered_set<int> seen;
        for (auto& a : all) if (seen.insert(group[a.photo]).second) out[t].push_back(a);
    }, [&](float f) { return c.progress("Aligning photos", f); });
}

// Near-identical shots (bursts, re-saved copies) share a group so that they count as one photo.
std::vector<int> groupDuplicates(const Context& c) {
    std::vector<int> group(c.store.photos().size());
    std::iota(group.begin(), group.end(), 0);
    size_t n = c.photos.size();
    std::vector<Desc> d(n);
    std::vector<float> aspect(n);
    DescWeights w = makeWeights(0);
    parallelFor((int)n, 32, [&](int b, int e, int) {
        for (int i = b; i < e; i++) {
            Image im = c.store.image(c.photos[i]);
            aspect[i] = (float)im.w / im.h;
            float y[256], cb[64], cr[64];
            sampleGrid(im, im.w / 2.f, im.h / 2.f, (float)im.w, 0, 0, (float)im.h, DESC_N, y, cb, cr);
            describe(y, cb, cr, w, d[i]);
        }
    });
    std::vector<int> first(n);
    parallelFor((int)n, 32, [&](int b, int e, int) {
        for (int i = b; i < e; i++) {
            first[i] = i;
            for (int j = 0; j < i; j++) {
                if (std::fabs(d[i].dc[0] - d[j].dc[0]) > 9 || std::fabs(aspect[i] / aspect[j] - 1) > .04f) continue;
                if (acDistance(d[i].ac, d[j].ac) < 60 * w.scale * w.scale) { first[i] = j; break; }
            }
        }
    });
    for (size_t i = 0; i < n; i++) {
        if (first[i] != (int)i) first[i] = first[first[i]];
        group[c.photos[i]] = c.photos[first[i]];
    }
    return group;
}

// Chooses one candidate per tile, minimising the summed error while no photo is used more than maxUses
// times and repeats keep their distance.
class Assigner {
public:
    Assigner(const std::vector<Tile>& tiles, std::vector<std::vector<Candidate>>& cands, const std::vector<int>& group,
             std::vector<float> weight,
             int uses, float spacing)
        : tiles_(tiles), cands_(cands), group_(group), weight_(std::move(weight)), uses_(uses), spacing_(spacing), pick_(tiles.size(), -1) {}

    void run() {
        std::vector<int> order(tiles_.size());
        std::iota(order.begin(), order.end(), 0);
        auto regret = [&](int t) {
            auto& c = cands_[t];
            size_t k = std::min<size_t>(c.size(), 6) - 1;
            return c.empty() ? 0.f : (c[k].cost - c[0].cost) * area(t);
        };
        std::sort(order.begin(), order.end(), [&](int a, int b) { return regret(a) > regret(b); });
        for (int t : order)
            for (size_t k = 0; k < cands_[t].size(); k++)
                if (blockers(t, (int)k, -1).empty()) { set(t, (int)k); break; }
        for (int pass = 0; pass < 30 && improve(); pass++) {}
    }
    int pick(int t) const { return pick_[t]; }
    int used(int g) const { auto it = where_.find(g); return it == where_.end() ? 0 : (int)it->second.size(); }
    void set(int t, int k) {
        if (pick_[t] >= 0) { auto& v = where_[g(t, pick_[t])]; v.erase(std::find(v.begin(), v.end(), t)); }
        pick_[t] = k;
        if (k >= 0) where_[g(t, k)].push_back(t);
    }

private:
    float area(int t) const { return weight_[t]; }  // importance times area
    int g(int t, int k) const { return group_[cands_[t][k].photo]; }
    float cost(int t, int k) const { return k < 0 ? 1e12f : cands_[t][k].cost * area(t); }

    // Tiles that must give up the photo before tile t can use it.
    std::vector<int> blockers(int t, int k, int ignore) const {
        std::vector<int> r;
        auto it = where_.find(g(t, k));
        if (it == where_.end()) return r;
        int others = 0;
        for (int o : it->second) {
            if (o == t || o == ignore) continue;
            others++;
            if (std::hypot(tiles_[o].cx - tiles_[t].cx, tiles_[o].cy - tiles_[t].cy) < spacing_) r.push_back(o);
        }
        if (others >= uses_ && r.empty()) {  // full: the occupant with the cheapest way out
            int best = -1; float bv = 1e30f;
            for (int o : it->second) if (o != t && o != ignore) {
                float v = 1e29f;
                for (size_t j = 0; j < cands_[o].size(); j++) if (g(o, (int)j) != it->first) { v = cost(o, (int)j) - cost(o, pick_[o]); break; }
                if (v < bv) { bv = v; best = o; }
            }
            if (best >= 0) r.push_back(best);
        }
        return r;
    }

    bool improve() {
        bool any = false;
        for (int t = 0; t < (int)tiles_.size(); t++) {
            int limit = pick_[t] < 0 ? (int)cands_[t].size() : pick_[t];
            for (int k = 0; k < limit; k++) {
                auto b = blockers(t, k, -1);
                if (b.empty()) { set(t, k); any = true; break; }
                if (b.size() > 1) continue;
                float gain = cost(t, pick_[t]) - cost(t, k);
                int o = b[0], oldT = pick_[t], oldO = pick_[o];
                set(o, -1); set(t, k);
                int alt = -1;
                if (blockers(t, k, -1).empty())
                    for (size_t j = 0; j < cands_[o].size(); j++) {
                        if (cost(o, (int)j) - cost(o, oldO) >= gain - 1e-3f * std::fabs(gain)) break;
                        if (blockers(o, (int)j, -1).empty()) { alt = (int)j; break; }
                    }
                if (alt >= 0) { set(o, alt); any = true; break; }
                set(t, oldT); set(o, oldO);
            }
        }
        return any;
    }

    const std::vector<Tile>& tiles_;
    std::vector<std::vector<Candidate>>& cands_;
    const std::vector<int>& group_;
    std::vector<float> weight_;
    int uses_;
    float spacing_;
    std::vector<int> pick_;
    std::unordered_map<int, std::vector<int>> where_;
};

float visibleShare(const Context& c, const Tile& t) {
    if (t.poly.empty() && t.mask.empty()) return 1;
    constexpr int N = 16;
    int n = 0;
    for (int j = 0; j < N; j++)
        for (int i = 0; i < N; i++) n += tileVisible(t, (i + .5f) / N - .5f, (j + .5f) / N - .5f, c.target.w, c.target.h);
    return std::max(1, n) / (float)(N * N);
}

std::vector<Tile> makeLayout(const Context& c) {
    switch (c.s.style) {
        case STYLE_ADAPTIVE: return layoutAdaptive(c);
        case STYLE_POLYGONS: return layoutPolygons(c);
        case STYLE_COLLAGE: return layoutCollage(c);
        default: return layoutGrid(c);
    }
}

}  // namespace

Result generate(PhotoStore& store, const uint32_t* target, int w, int h, const Settings& s,
                const std::unordered_set<int64_t>* allowed, const Progress& progress) {
    Result r;
    r.w = w; r.h = h;
    store.map();
    std::vector<int> photos;
    for (size_t i = 0; i < store.photos().size(); i++)
        if ((!allowed || allowed->count(store.photos()[i].id)) && store.image((int)i).w) photos.push_back((int)i);
    if (photos.empty()) { r.error = "No usable photos"; return r; }

    OwnedImage img = buildImage(target, w, h, w, h, Image::MAX_LEVELS);
    DescWeights weights = makeWeights(s.lines);
    Context c{store, img.img, s, weights, photos,
              [&](const char* stage, float f) { return !progress || progress(stage, f); }};
    auto cancelled = [&] { r.tiles.clear(); r.error = "cancelled"; return r; };

    std::vector<int> group = groupDuplicates(c);
    std::vector<Tile> tiles = makeLayout(c);
    if (tiles.empty()) return cancelled();
    // Collage tiles are tilted themselves, the photos lie straight in them.
    Settings straight = s;
    straight.maxTilt = 0;
    Context mc{store, img.img, s.style == STYLE_COLLAGE ? straight : s, weights, photos, c.progress};
    std::vector<std::vector<Candidate>> cands;
    if (!match(mc, tiles, photos, group, "Searching the library", cands)) return cancelled();

    std::unordered_set<int> groups;
    for (int p : photos) groups.insert(group[p]);
    int uses = std::max(s.maxUses, (int)((tiles.size() + groups.size() - 1) / groups.size()));
    float spacing = uses > 1 ? std::min(.55f * std::sqrt((float)w * h / uses), .3f * std::hypot((float)w, (float)h)) : 0;
    std::vector<float> weight;
    for (auto& t : tiles) weight.push_back(t.w * t.h * visibleShare(c, t) * importance(c, t.cx, t.cy));
    Assigner a(tiles, cands, group, weight, uses, spacing);
    a.run();

    // Tiles whose whole shortlist is taken get a fresh search among photos that are still free.
    std::vector<int> open;
    for (size_t t = 0; t < tiles.size(); t++) if (a.pick((int)t) < 0) open.push_back((int)t);
    if (!open.empty()) {
        std::vector<int> free;
        for (int p : photos) if (a.used(group[p]) < uses) free.push_back(p);
        std::vector<Tile> sub;
        for (int t : open) sub.push_back(tiles[t]);
        std::vector<std::vector<Candidate>> extra;
        if (!match(mc, sub, free, group, "Filling remaining tiles", extra)) return cancelled();
        for (size_t i = 0; i < open.size(); i++) {
            int t = open[i], best = -1, fallback = -1;
            for (auto& e : extra[i]) {
                cands[t].push_back(e);
                int k = (int)cands[t].size() - 1, used = a.used(group[e.photo]);
                if (best < 0 && used < uses) best = k;
            }
            if (best < 0) {  // still contested: take the least used photo
                int least = 1 << 30;
                for (size_t k = 0; k < cands[t].size(); k++) {
                    int used = a.used(group[cands[t][k].photo]);
                    if (used < least) { least = used; fallback = (int)k; }
                }
                best = fallback;
            }
            if (best >= 0) a.set(t, best);
        }
    }

    for (size_t t = 0; t < tiles.size(); t++) {
        TileResult tr;
        tr.tile = tiles[t];
        int k = std::max(0, a.pick((int)t));
        if (cands[t].empty()) { r.tiles.clear(); r.error = "No usable photos"; return r; }
        tr.cands.push_back(cands[t][k]);
        for (size_t i = 0; i < cands[t].size() && tr.cands.size() < RESULT_KEEP; i++)
            if ((int)i != k) tr.cands.push_back(cands[t][i]);
        r.tiles.push_back(std::move(tr));
    }
    std::stable_sort(r.tiles.begin(), r.tiles.end(), [](auto& x, auto& y) { return x.tile.z < y.tile.z; });
    return r;
}

// All lengths are fractions: tiles of the target width, photo positions of the photo's own width/height.
// Placement in the photo is described in MosaicResult.kt.
std::string toJson(const Result& r, const PhotoStore& store) {
    std::string o;
    char b[256];
    auto add = [&](const char* f, auto... v) { int n = std::snprintf(b, sizeof b, f, v...); o.append(b, std::min<int>(n, sizeof b - 1)); };
    float k = 1.f / std::max(1, r.w);
    add("{\"aspect\":%.6f,\"tiles\":[", (float)r.w / std::max(1, r.h));
    bool first = true;
    for (auto& t : r.tiles) {
        add("%s{\"cx\":%.6f,\"cy\":%.6f,\"w\":%.6f,\"h\":%.6f,\"a\":%.5f,\"poly\":[", first ? "" : ",", t.tile.cx * k,
            t.tile.cy * k, t.tile.w * k, t.tile.h * k, t.tile.angle);
        first = false;
        for (size_t i = 0; i < t.tile.poly.size(); i++)
            add("%s%.6f,%.6f", i ? "," : "", t.tile.poly[i].x * k, t.tile.poly[i].y * k);
        o += "],\"cands\":[";
        for (size_t i = 0; i < t.cands.size(); i++) {
            const Candidate& c = t.cands[i];
            const auto& p = store.photos()[c.photo];
            // s: width of the tile's crop as a fraction of the photo width
            float cropW = c.xf.s * std::sqrt(t.tile.w / t.tile.h) / p.tw;
            add("%s{\"id\":%lld,\"x\":%.5f,\"y\":%.5f,\"s\":%.5f,\"t\":%.5f,\"m\":%d,", i ? "," : "", (long long)p.id,
                c.xf.cx / p.tw, c.xf.cy / p.th, cropW, c.xf.theta, c.xf.mirror ? 1 : 0);
            add("\"g\":%.4f,\"my\":%.2f,\"dy\":%.2f,\"db\":%.2f,\"dr\":%.2f,\"e\":%.2f}", c.rc.gain, c.rc.meanY, c.rc.dy,
                c.rc.dcb, c.rc.dcr, c.cost);
        }
        o += "]}";
    }
    o += "]}";
    return o;
}

}  // namespace mosaic
