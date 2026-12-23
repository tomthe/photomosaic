#include <cstdio>
#include <numeric>
#include "align.h"
#include "cutouts.h"
#include "renderer.h"

namespace mosaic {

namespace {

constexpr int GROUND = 96;       // width of the picture that gaps between pieces show
constexpr int RESULT_KEEP = 24;  // alternatives reported per tile
constexpr int SCAN_KEEP = 80;    // photos per tile that survive the scan
constexpr int FINE_KEEP = 40;    // photos per tile that are aligned once more with a closer look
constexpr int ALIGN_STEPS = 5, FINE_STEPS = 3;

using Shortlists = std::vector<std::vector<Candidate>>;  // photos for each tile, the best ones first

struct Hit {
    float d;
    int photo;
    Xform x;
    bool operator<(const Hit& o) const { return d < o.d || (d == o.d && photo < o.photo); }
};

// Keeps the best placements per tile, at most one per photo.
bool scan(const Context& c, const std::vector<Tile>& tiles, const std::vector<int>& photos, const char* stage,
          std::vector<std::vector<Hit>>& out) {
    const Metric metric(c.s, c.coder);
    std::vector<float> aspects;
    for (auto& t : tiles) aspects.push_back(t.w / t.h);
    const AspectClasses classes(aspects);
    const size_t nt = tiles.size(), nc = classes.aspects.size();
    std::vector<Query> queries(nt);
    std::vector<std::vector<int>> byClass(nc);
    for (size_t i = 0; i < nt; i++) { queries[i] = Query(describeTile(c, tiles[i])); byClass[classes.of(aspects[i])].push_back((int)i); }

    struct Worker { PhotoScanner scanner; Shots shots; std::vector<std::vector<Hit>> heaps; };
    std::vector<std::unique_ptr<Worker>> workers(workerCount());
    auto worker = [&](int tid) -> Worker& {
        if (!workers[tid]) workers[tid].reset(new Worker{{c.s, c.coder, true}, {}, std::vector<std::vector<Hit>>(nt)});
        return *workers[tid];
    };
    // Replaces the hit if the prepared shots contain a better one that costs at most limit.
    auto search = [&](const Worker& w, int tile, int photo, float limit, Hit& hit) {
        bool mirrored = false;
        int i = metric.best(queries[tile], w.shots, limit, mirrored);
        if (i < 0) return false;
        hit = {limit, photo, w.shots.x[i]};
        hit.x.mirror = mirrored;  // mirroring x inside the tile turns R(theta) into R(theta) * M
        return true;
    };
    // Once one thread has found enough photos for a tile, the others can skip everything worse.
    std::vector<std::atomic<float>> bound(nt);
    for (auto& b : bound) b = 1e29f;
    const bool tilt = PhotoScanner(c.s, c.coder, true).tilts();
    bool ok = parallelFor((int)photos.size(), 8, [&](int b, int e, int tid) {
        Worker& w = worker(tid);
        for (int p = b; p < e; p++) {
            if (!w.scanner.load(c.store.image(photos[p]))) continue;
            for (size_t k = 0; k < nc; k++) {
                if (byClass[k].empty()) continue;
                w.scanner.shots(classes.aspects[k], false, w.shots);
                for (int t : byClass[k]) {
                    Hit hit;
                    if (!search(w, t, photos[p], bound[t].load(std::memory_order_relaxed), hit)) continue;
                    auto& h = w.heaps[t];
                    if ((int)h.size() == SCAN_KEEP) {
                        if (!(hit < h.front())) continue;
                        std::pop_heap(h.begin(), h.end()); h.pop_back();
                    }
                    h.push_back(hit);
                    std::push_heap(h.begin(), h.end());
                    if ((int)h.size() == SCAN_KEEP) {
                        float worst = h.front().d, old = bound[t].load(std::memory_order_relaxed);
                        while (worst < old && !bound[t].compare_exchange_weak(old, worst, std::memory_order_relaxed)) {}
                    }
                }
            }
        }
    }, [&](float f) { return c.progress(stage, tilt ? f * .7f : f); });
    if (!ok) return false;
    out.assign(nt, {});
    for (size_t t = 0; t < nt; t++) {
        for (auto& w : workers) if (w) out[t].insert(out[t].end(), w->heaps[t].begin(), w->heaps[t].end());
        std::sort(out[t].begin(), out[t].end());
        if ((int)out[t].size() > SCAN_KEEP) out[t].resize(SCAN_KEEP);
    }
    if (!tilt) return true;

    // The photos that fit when upright are tried at other angles too.
    struct Use { int photo, cls, tile, index; };
    std::vector<Use> uses;
    for (size_t k = 0; k < nc; k++)
        for (int t : byClass[k]) for (int i = 0; i < (int)out[t].size(); i++) uses.push_back({out[t][i].photo, (int)k, t, i});
    std::stable_sort(uses.begin(), uses.end(), [](const Use& a, const Use& b) { return a.photo < b.photo; });
    std::vector<int> starts;
    for (int i = 0; i < (int)uses.size(); i++) if (!i || uses[i].photo != uses[i - 1].photo) starts.push_back(i);
    starts.push_back((int)uses.size());
    return parallelFor((int)starts.size() - 1, 8, [&](int b, int e, int tid) {
        Worker& w = worker(tid);
        for (int s = b; s < e; s++) {
            w.scanner.load(c.store.image(uses[starts[s]].photo));
            for (int i = starts[s]; i < starts[s + 1]; i++) {
                const Use& u = uses[i];
                if (i == starts[s] || u.cls != uses[i - 1].cls) w.scanner.shots(classes.aspects[u.cls], true, w.shots);
                Hit& hit = out[u.tile][u.index];
                search(w, u.tile, u.photo, hit.d, hit);
            }
        }
    }, [&](float f) { return c.progress(stage, .7f + .3f * f); });
}

bool match(const Context& c, const std::vector<Tile>& tiles, const std::vector<int>& photos,
           const std::vector<int>& group, const char* scanStage, Shortlists& out) {
    std::vector<std::vector<Hit>> hits;
    if (!scan(c, tiles, photos, scanStage, hits)) return false;
    out.assign(tiles.size(), {});
    return parallelFor((int)tiles.size(), 1, [&](int t, int, int) {
        auto better = [](const Candidate& a, const Candidate& b) { return a.cost < b.cost || (a.cost == b.cost && a.photo < b.photo); };
        const Aligner<16> coarse(c, tiles[t]);
        std::vector<Candidate> all;
        for (auto& h : hits[t]) {
            all.push_back({h.photo, h.x, {}, 0});
            coarse.refine(c.store.image(h.photo), all.back(), ALIGN_STEPS);
        }
        std::sort(all.begin(), all.end(), better);
        const Aligner<32> fine(c, tiles[t]);
        const auto rest = all.begin() + std::min<size_t>(all.size(), FINE_KEEP);
        for (auto a = all.begin(); a < rest; a++) fine.refine(c.store.image(a->photo), *a, FINE_STEPS);
        std::sort(all.begin(), rest, better);
        // A closer look finds more differences, so the costs of the rest don't compare. They stay behind.
        for (auto a = rest; a < all.end(); a++) a->cost = std::max(a->cost, rest[-1].cost);
        std::unordered_set<int> seen;
        for (auto& a : all) if (seen.insert(group[a.photo]).second) out[t].push_back(a);
    }, [&](float f) { return c.progress("Aligning photos", f); });
}

// Near-identical shots (bursts, re-saved copies) share a group so that they count as one photo.
std::vector<int> groupDuplicates(const Context& c) {
    std::vector<int> group(c.store.photos().size());
    std::iota(group.begin(), group.end(), 0);
    const int n = (int)c.photos.size();
    struct Entry { Desc d; float aspect; int photo; };
    std::vector<Entry> all(n);
    const Coder plain(1, 0, 0);
    parallelFor(n, 32, [&](int b, int e, int) {
        constexpr int N = 16;
        Raster r;
        r.resize(N, N);
        Projector p;
        for (int i = b; i < e; i++) {
            Image im = c.store.image(c.photos[i]);
            sampleGrid(im, im.w / 2.f, im.h / 2.f, (float)im.w, 0, 0, (float)im.h, N, N, r.y.data(), r.cb.data(), r.cr.data());
            p.rows(r, 0, N, 0, N);
            p.describe(0, N, plain, all[i].d);
            all[i].aspect = (float)im.w / im.h; all[i].photo = c.photos[i];
        }
    });
    std::vector<int> order(n), first(n);
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int a, int b) { return all[a].d.y < all[b].d.y || (all[a].d.y == all[b].d.y && a < b); });
    // Only photos of similar brightness need to be compared.
    parallelFor(n, 32, [&](int b, int e, int) {
        for (int i = b; i < e; i++) {
            const Entry& x = all[order[i]];
            int best = order[i];
            for (int dir = -1; dir <= 1; dir += 2)
                for (int j = i + dir; j >= 0 && j < n && std::fabs(all[order[j]].d.y - x.d.y) <= 9; j += dir) {
                    const Entry& o = all[order[j]];
                    if (order[j] >= best || std::fabs(o.aspect / x.aspect - 1) > .04f) continue;
                    float slope = plain.slope * ((o.d.sx - x.d.sx) * (o.d.sx - x.d.sx) + (o.d.sy - x.d.sy) * (o.d.sy - x.d.sy));
                    if (slope + plain.perUnit * distance32(o.d.code.ac, x.d.code.ac) < 60 &&
                        slope + plain.perUnit * (distance32(o.d.code.ac, x.d.code.ac) + distance32(o.d.code.ac + HALF, x.d.code.ac + HALF)) < 60)
                        best = order[j];
                }
            first[order[i]] = best;
        }
    });
    for (int i = 0; i < n; i++) {
        first[i] = first[first[i]];
        group[c.photos[i]] = c.photos[first[i]];
    }
    return group;
}

// Chooses one candidate per tile, minimising the summed error while no photo is used more than maxUses
// times and repeats keep their distance.
class Assigner {
public:
    Assigner(const std::vector<Tile>& tiles, const Shortlists& cands, const std::vector<int>& group,
             const std::vector<float>& weight, int uses, float spacing)
        : tiles_(tiles), cands_(cands), group_(group), weight_(weight), uses_(uses), spacing_(spacing), pick_(tiles.size(), -1) {}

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
    const Shortlists& cands_;
    const std::vector<int>& group_;
    const std::vector<float>& weight_;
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

// The fewer tiles there are, the more depends on where their borders lie, and the less it costs to try several ways.
Layouts makeLayouts(const Context& c) {
    const int n = c.s.tiles > 40 ? 1 : std::min(12, 120 / std::max(1, c.s.tiles));
    switch (c.s.style) {
        case STYLE_ADAPTIVE: return layoutAdaptive(c, n);
        case STYLE_POLYGONS: return layoutPolygons(c, n);
        case STYLE_COLLAGE: return layoutCollage(c, n);
        default: return {layoutGrid(c)};
    }
}

// Distributes the photos over the tiles of a layout. Returns the mean cost, or a negative number if cancelled.
double distribute(const Context& c, const std::vector<int>& group, const std::vector<Tile>& tiles, Shortlists& cands,
                  std::vector<TileResult>& out) {
    std::unordered_set<int> groups;
    for (int p : c.photos) groups.insert(group[p]);
    const int uses = std::max(c.s.maxUses, (int)((tiles.size() + groups.size() - 1) / groups.size()));
    const float w = c.target.w, h = c.target.h;
    const float spacing = uses > 1 ? std::min(.55f * std::sqrt(w * h / uses), .3f * std::hypot(w, h)) : 0;
    std::vector<float> weight;
    for (auto& t : tiles) weight.push_back(t.w * t.h * visibleShare(c, t) * importance(c, t.cx, t.cy));
    Assigner a(tiles, cands, group, weight, uses, spacing);
    a.run();

    // Tiles whose whole shortlist is taken get a fresh search among photos that are still free.
    std::vector<int> open;
    for (size_t t = 0; t < tiles.size(); t++) if (a.pick((int)t) < 0) open.push_back((int)t);
    if (!open.empty()) {
        std::vector<int> free;
        for (int p : c.photos) if (a.used(group[p]) < uses) free.push_back(p);
        std::vector<Tile> sub;
        for (int t : open) sub.push_back(tiles[t]);
        Shortlists extra;
        if (!match(c, sub, free, group, "Filling remaining tiles", extra)) return -1;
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
            a.set(t, best);
        }
    }

    double cost = 0, area = 0;
    out.clear();
    for (size_t t = 0; t < tiles.size(); t++) {
        TileResult r;
        r.tile = tiles[t];
        const int k = a.pick((int)t);
        r.cands.push_back(cands[t][k]);
        for (size_t i = 0; i < cands[t].size() && r.cands.size() < RESULT_KEEP; i++)
            if ((int)i != k) r.cands.push_back(cands[t][i]);
        cost += weight[t] * r.cands[0].cost; area += weight[t];
        out.push_back(std::move(r));
    }
    return cost / area;
}

}  // namespace

Result generate(const Snapshot& store, const uint32_t* target, int w, int h, const Settings& s,
                const std::unordered_set<int64_t>* allowed, const Progress& progress, const Snapshot* pieces,
                const Subject* subject) {
    Result r;
    r.w = w; r.h = h;
    const int own = s.own ? store.find(s.own) : -1;
    std::vector<int> photos;
    for (int i = 0; i < (int)store.photos().size(); i++)
        if ((!allowed || allowed->count(store.photos()[i].id) || i == own) && store.image(i).w) photos.push_back(i);

    OwnedImage img = buildImage(target, w, h, w, h, Image::MAX_LEVELS);
    const Coder coder(s.colourWeight(), s.lineWeight(), s.slopeC());
    Context c{store, img.img, s, coder, photos,
              [&](const char* stage, float f) { return !progress || progress(stage, f); }};
    auto cancelled = [&] { r.tiles.clear(); r.error = "cancelled"; return r; };

    const std::vector<int> group = groupDuplicates(c);
    if (own >= 0) photos.erase(std::remove_if(photos.begin(), photos.end(), [&](int p) { return group[p] == group[own]; }), photos.end());
    if (photos.empty()) { r.error = "No usable photos"; return r; }
    if (s.style >= STYLE_SEGMENTS) {
        if (!pieces || !cutouts(c, *pieces, group, subject, r)) return cancelled();
        r.groundW = GROUND; r.groundH = std::max(2, GROUND * h / w);
        const OwnedImage owned = buildImage(target, w, h, r.groundW, r.groundH, 1);
        const Image& small = owned.img;
        for (int i = 0; i < r.groundW * r.groundH; i++) {
            const int at = i / r.groundW / 2 * small.cb[0].w + i % r.groundW / 2;
            const float y = small.y[0].d[i], cb = (float)small.cb[0].d[at] - 128, cr = (float)small.cr[0].d[at] - 128;
            auto level = [](float v) { return (uint32_t)std::clamp(v + .5f, 0.f, 255.f); };
            r.ground.push_back(255u << 24 | level(y + 1.402f * cr) << 16 | level(y - .344136f * cb - .714136f * cr) << 8 | level(y + 1.772f * cb));
        }
        return r;
    }
    const Layouts layouts = makeLayouts(c);
    if (layouts.empty() || layouts[0].empty()) return cancelled();
    // Collage tiles are tilted themselves, the photos lie straight in them.
    Settings straight = s;
    straight.maxTilt = 0;
    const Context mc{store, img.img, s.style == STYLE_COLLAGE ? straight : s, coder, photos, c.progress};
    // One pass over the library serves all layouts, then the one that turned out best is kept.
    std::vector<Tile> tiles;
    for (auto& l : layouts) tiles.insert(tiles.end(), l.begin(), l.end());
    Shortlists cands;
    if (!match(mc, tiles, photos, group, "Searching the library", cands)) return cancelled();
    for (auto& l : cands) if (l.empty()) { r.error = "No usable photos"; return r; }
    double least = -1;
    auto next = cands.begin();
    for (auto& l : layouts) {
        Shortlists own(next, next + l.size());
        next += l.size();
        std::vector<TileResult> result;
        const double cost = distribute(mc, group, l, own, result);
        if (cost < 0) return cancelled();
        if (least < 0 || cost < least) { least = cost; r.tiles = std::move(result); }
    }
    std::stable_sort(r.tiles.begin(), r.tiles.end(), [](auto& x, auto& y) { return x.tile.z < y.tile.z; });
    return r;
}

Placed place(const Result& r, const Tile& t, const Candidate& c, const Snapshot& store) {
    const auto& p = store.photos()[c.photo];
    const float k = 1.f / std::max(1, r.w);
    Placed o{t.cx * k, t.cy * k, t.w * k, t.h * k, t.angle, c.xf.cx / p.tw, c.xf.cy / p.th,
             c.xf.s * std::sqrt(t.w / t.h) / p.tw, c.xf.theta, c.xf.mirror, c.rc, t.poly, {}};
    for (Pt& v : o.poly) v = {v.x * k, v.y * k};
    if (c.cut) {
        // Backwards from the photo to the mosaic.
        const float back = o.w / (o.s * p.tw), cp = std::cos(o.theta), sp = std::sin(o.theta), ct = std::cos(o.angle), st = std::sin(o.angle);
        o.clip.swap(o.poly);
        for (const Pt& v : *c.cut) {
            const float x = (v.x - o.x) * p.tw * back, y = (v.y - o.y) * p.th * back;
            const float u = (o.mirror ? -1.f : 1.f) * (cp * x + sp * y), w = cp * y - sp * x;
            o.poly.push_back({o.cx + ct * u - st * w, o.cy + st * u + ct * w});
        }
    }
    return o;
}

// Cuts off what a polygon has outside of a box. All windings inside stay the same.
static std::vector<Pt> crop(std::vector<Pt> p, Pt lo, Pt hi) {
    for (int side = 0; side < 4; side++) {
        float Pt::*axis = side < 2 ? &Pt::x : &Pt::y;
        const float border = side % 2 ? hi.*axis : lo.*axis, dir = side % 2 ? -1.f : 1.f;
        std::vector<Pt> q;
        auto push = [&](Pt v) {
            // Of several points on the border only the first and the last matter.
            const size_t n = q.size();
            if (n > 1 && v.*axis == border && q[n - 1].*axis == border && q[n - 2].*axis == border) q[n - 1] = v; else q.push_back(v);
        };
        for (size_t i = 0; i < p.size(); i++) {
            const Pt a = p[i], b = p[(i + 1) % p.size()];
            const float da = (a.*axis - border) * dir, db = (b.*axis - border) * dir;
            if (da >= 0) push(a);
            if ((da >= 0) == (db >= 0)) continue;
            const float k = da / (da - db);
            Pt v{a.x + k * (b.x - a.x), a.y + k * (b.y - a.y)};
            v.*axis = border;
            push(v);
        }
        p.swap(q);
    }
    return p;
}

// The fields are described in Model.kt.
std::string toJson(const Result& r, const Snapshot& store) {
    std::string o;
    char b[256];
    auto add = [&](const char* f, auto... v) { int n = std::snprintf(b, sizeof b, f, v...); o.append(b, std::min<int>(n, sizeof b - 1)); };
    auto addAll = [&](const char* name, const std::vector<Pt>& p) {
        add("\"%s\":[", name);
        for (size_t i = 0; i < p.size(); i++) add("%s%.5f,%.5f", i ? "," : "", p[i].x, p[i].y);
        o += "]";
    };
    add("{\"aspect\":%.6f,", (float)r.w / std::max(1, r.h));
    if (!r.ground.empty()) {
        add("\"ground\":{\"w\":%d,\"px\":[", r.groundW);
        for (size_t i = 0; i < r.ground.size(); i++) add("%s%d", i ? "," : "", (int)r.ground[i]);
        o += "]},";
    }
    o += "\"tiles\":[";
    for (auto& t : r.tiles) {
        std::vector<Placed> all;
        Pt lo{1e9f, 1e9f}, hi{-1e9f, -1e9f};
        for (auto& c : t.cands) {
            all.push_back(place(r, t.tile, c, store));
            for (Pt v : all.back().poly) { lo = {std::min(lo.x, v.x), std::min(lo.y, v.y)}; hi = {std::max(hi.x, v.x), std::max(hi.y, v.y)}; }
        }
        const Placed& f = all[0];
        const bool cut = t.cands[0].cut != nullptr;
        add("%s{\"cx\":%.6f,\"cy\":%.6f,\"w\":%.6f,\"h\":%.6f,\"a\":%.5f,", &t == &r.tiles[0] ? "" : ",", f.cx, f.cy, f.w, f.h, f.angle);
        // Only the surroundings of the pieces matter.
        addAll("poly", cut ? crop(f.clip, {lo.x - .002f, lo.y - .002f}, {hi.x + .002f, hi.y + .002f}) : f.poly);
        o += ",\"cands\":[";
        for (size_t i = 0; i < all.size(); i++) {
            const Placed& p = all[i];
            const Recolor& c = p.rc;
            add("%s{\"id\":%lld,\"x\":%.5f,\"y\":%.5f,\"s\":%.5f,\"t\":%.5f,\"m\":%d,", i ? "," : "",
                (long long)store.photos()[t.cands[i].photo].id, p.x, p.y, p.s, p.theta, p.mirror ? 1 : 0);
            add("\"g\":%.4f,\"my\":%.2f,\"dy\":%.2f,\"db\":%.2f,\"dr\":%.2f,", c.gain, c.meanY, c.shift[0], c.shift[1], c.shift[2]);
            add("\"sl\":[%.2f,%.2f,%.2f,%.2f,%.2f,%.2f],\"e\":%.2f", c.slopeX[0], c.slopeY[0], c.slopeX[1], c.slopeY[1], c.slopeX[2],
                c.slopeY[2], t.cands[i].cost);
            if (cut) { o += ","; addAll("cut", p.poly); }
            o += "}";
        }
        o += "]}";
    }
    o += "]}";
    return o;
}

}  // namespace mosaic
