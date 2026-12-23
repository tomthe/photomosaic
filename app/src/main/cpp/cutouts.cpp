#include <deque>
#include <random>
#include "coverage.h"
#include "cutouts.h"
#include "segments.h"

namespace mosaic {

namespace {

constexpr int PIXELS = 220'000;  // of the picture the search works on
constexpr int SUPERPIXELS = 1700;
constexpr int TURNS = 24, SIZES = 3, VARIANTS = TURNS * 2 * SIZES;
constexpr float FULL_TURN = 2 * (float)M_PI, STEP = FULL_TURN / TURNS;
constexpr float SIZE[SIZES] = {1.06f, .8f, 1.4f};  // area of a piece relative to the region it is tried on
constexpr float EXTENT = 4.4f;                     // width of the grids around a region of area 1
constexpr int GRID = 80, TONES = 40;               // their resolution for shapes and for colours
constexpr int ROUGH = 160, KEEP = 16;              // pieces per region that survive the first and the second look
constexpr int REFINE = 22;                         // attempts to improve the place of a piece, four times
constexpr float ENLARGE = 78;                      // largest scale from the photo in the index to a mosaic of 10 megapixels
constexpr float MAIN = .65f, GAPS = .85f;          // shares of the pieces that are used before gaps are filled, and after
constexpr float WIDE = .01f;                       // radius of gaps that catch the eye, as a fraction of the picture's size
constexpr float WRONG = 200;                       // squared difference that calls for a correction
constexpr float EMPTY = 1000;                      // and what a place without a piece counts there
constexpr int OWN = 3;                             // pieces that every important place may get, however few there are

// What things cost, in squared differences per pixel.
struct Rules {
    float hole;     // a part of the region that the piece leaves empty
    float other;    // a part of the piece on neighbouring regions
    float unseen;   // a part of the piece that is hidden or cut off
    float spill;    // a part of the piece across the outline of the subject
    bool zones;     // whether pieces are cut off at lines
    float strong;   // with at least this contrast
    float rangeY, rangeC, gainLo, gainHi, tilt, enlarge;
    bool mirror;

    // What recolouring can't make up for if the means differ by d, and a little for what it does.
    static float leftover(float d, float range) {
        d = std::fabs(d);
        const float in = std::min(d, range), over = d - in;
        return over * over + .15f * in * in;
    }
    float colour(const float* a, const float* b) const {
        return leftover(a[0] - b[0], rangeY) + leftover(a[1] - b[1], rangeC) + leftover(a[2] - b[2], rangeC);
    }
};

float square(const float* a, const float* b) {
    float d = 0;
    for (int k = 0; k < 3; k++) d += (a[k] - b[k]) * (a[k] - b[k]);
    return d;
}

// Weighted sums over samples of a piece (y) and of the picture below (t), for colours only of the differences.
struct Sums {
    float n = 0, y = 0, t = 0, yy = 0, tt = 0, yt = 0, b = 0, bb = 0, r = 0, rr = 0;
    // Squared differences that remain after recolouring.
    float error(const Rules& k) const {
        if (n < 1e-3f) return 0;
        const float vy = std::max(0.f, yy - y * y / n), vt = std::max(0.f, tt - t * t / n), both = yt - y * t / n;
        const float gain = std::clamp(both / (vy + 1e-3f), k.gainLo, k.gainHi), db = b / n, dr = r / n;
        return std::max(0.f, vt - 2 * gain * both + gain * gain * vy) + std::max(0.f, bb - n * db * db) +
               std::max(0.f, rr - n * dr * dr) +
               n * (k.leftover((y - t) / n, k.rangeY) + k.leftover(db, k.rangeC) + k.leftover(dr, k.rangeC));
    }
};

// A piece as the first look sees it.
struct Entry {
    uint64_t cells[4];
    float mean[3];
    float flaw;                // what it always costs
    int photo, group, record;  // in the store of pictures, and in the store of pieces
    uint16_t number;           // among the pieces of the photo
    uint8_t axis, stretch;
};

struct Place { float x = 0, y = 0, side = 0, turn = 0; bool mirror = false; };  // centre and width of a piece's window

struct Match {
    float cost = 1e30f;
    int entry = -1;
    Place place{};
    bool operator<(const Match& o) const { return cost < o.cost || (cost == o.cost && entry < o.entry); }
};

// Part of the picture that wants a piece: the superpixels of a segment, or the marked pixels.
struct Region {
    float x = 0, y = 0, area = 0, mean[3] = {}, axis = 0, stretch = 1;
    float size = 0;                 // pixels that belong to it, fewer than its area if it has holes
    float hidden = 1;               // how much of the usual price is asked for hidden parts of a piece
    bool marked = false;
    int from = 0, to = 0;           // ranks of its superpixels
    const uint8_t* show = nullptr;  // 1 for the superpixels on which its piece is visible
    uint32_t part = 0;              // SUBJECT or 0

    float side() const { return WINDOW * std::sqrt(area); }
};

struct Placed { Region region; std::vector<Candidate> cands; };

// What is known about a pixel: the rank of its superpixel, whether it belongs to the subject, whether nothing covers it
// yet, and whether it belongs to the region at work.
constexpr uint32_t RANK = 0xffff, SUBJECT = 1 << 16, OPEN = 1 << 17, MARK = 1 << 18;

// Where the samples of a piece lie on the grids around a region, for all turns, sides and sizes.
struct Tables {
    uint16_t cell[VARIANTS][CELLS * CELLS], tone[VARIANTS][64];
    Tables() {
        for (int v = 0; v < VARIANTS; v++) {
            const float a = (float)(v / (2 * SIZES)) * STEP, c = std::cos(a), s = std::sin(a);
            const float side = WINDOW * std::sqrt(SIZE[v % SIZES]) / EXTENT, m = v / SIZES % 2 ? -1.f : 1.f;
            auto fill = [&](int n, int grid, uint16_t* out) {
                for (int j = 0; j < n; j++)
                    for (int i = 0; i < n; i++) {
                        const float x = m * (((float)i + .5f) / (float)n - .5f) * side, y = (((float)j + .5f) / (float)n - .5f) * side;
                        const int gx = (int)((c * x - s * y + .5f) * (float)grid), gy = (int)((s * x + c * y + .5f) * (float)grid);
                        out[j * n + i] = (uint16_t)(gy * grid + gx);
                    }
            };
            fill(CELLS, GRID, cell[v]);
            fill(8, TONES, tone[v]);
        }
    }
};
const Tables& tables() { static const Tables t; return t; }

// Samples of a piece in its window: how much of each one it covers, luma and colours.
template <int N> struct alignas(32) Look { float m[N * N], y[N * N], cb[N * N], cr[N * N]; };

void unpack(uint32_t px, float* c) {
    c[0] = (float)(px & 255); c[1] = CHROMA * ((float)(px >> 8 & 255) - 128); c[2] = CHROMA * ((float)(px >> 16 & 255) - 128);
}

// Field weighs colours differently.
void colours(const SegmentTree::Node& a, float* c) { c[0] = a.c[0] + 128; c[1] = a.c[1] * CHROMA / 1.4f; c[2] = a.c[2] * CHROMA / 1.4f; }

class Maker {
public:
    Maker(const Context& c, const Snapshot& pieces, const std::vector<int>& group, const Subject* subject);
    bool run(Result& r);

private:
    void readPicture();
    void readPieces();
    void readZones();
    bool search();
    std::vector<int> choose(int wanted) const;
    std::vector<double> prices() const;
    int fillGaps(size_t smallest, int most);
    void underlay();
    int deepest(const std::vector<int>& pixels, int& middle);
    void correct(int most, float smallest, float largest);
    bool put(std::vector<Match> from, const Region& r, bool top, float limit = 1e30f);

    // How much a segment matters according to its centre, and whether that lies in an important place.
    float matters(const SegmentTree::Node& a) const { return importance(c_, a.x * field_.k, a.y * field_.k); }
    bool focused(const SegmentTree::Node& a) const { return !c_.s.focus.empty() && matters(a) > 8.9f; }
    Region region(int node) const;
    Region marked(const std::vector<int>& pixels);
    std::vector<Match> scan(const Region& r, bool top, int keep) const;
    Match compare(const Region& r, int entry, int variant, const float (*tone)[TONES * TONES], const float* inside, const float* outside) const;
    void refine(Match& m, const Region& r, bool top) const;
    template <int N> float judge(const Look<N>& l, const Region& r, const Place& p, bool top) const;
    Candidate candidate(const Match& m, const Region& r, bool top) const;
    Recolor recolor(const Look<32>& l, const Match& m, const Region& r, bool top) const;

    PieceInfo info(const Entry& e) const { PieceInfo i; std::memcpy(&i, pieces_.data(e.record) + e.number * sizeof i, sizeof i); return i; }
    std::vector<Pt> outline(const Entry& e) const;
    template <int N> Look<N> look(const Entry& e, const PieceInfo& i) const;
    template <int N, class F> void sample(const Place& p, F each) const;
    bool used(const Entry& e) const { return usage_[e.group] >= uses_; }
    bool turns(float a) const { return std::fabs(std::remainder(a, FULL_TURN)) <= rules_.tilt + STEP / 2; }
    // Whether a piece for the region would be visible at a pixel, and whether the pixel belongs to the region.
    static bool shows(const Region& r, uint32_t s, bool top) { return s && (top || s & OPEN) && r.show[s & RANK]; }
    static bool in(const Region& r, uint32_t s) { return r.marked ? s & MARK : (int)(s & RANK) >= r.from && (int)(s & RANK) < r.to; }
    template <class F> void beside(int p, F f) const {
        const int x = p % w_;
        if (x) f(p - 1);
        if (x + 1 < w_) f(p + 1);
        if (p >= w_) f(p - w_);
        if (p + w_ < (int)n_) f(p + w_);
    }

    const Context& c_;
    const Snapshot& pieces_;
    const std::vector<int>& group_;
    const Field field_;
    const int w_, h_;
    const size_t n_;
    Rules rules_{};
    struct Level { int w, h; std::vector<uint32_t> px; };  // luma, cb and cr in the lowest three bytes
    std::vector<Level> levels_;
    std::vector<uint32_t> state_;
    std::vector<float> error_;                 // squared difference to the picture so far
    SegmentTree tree_;
    std::vector<int> zone_, nodeZone_;         // of every superpixel, and of every node of the tree or -1 if there are several
    std::deque<std::vector<uint8_t>> shown_;
    std::vector<std::vector<uint8_t>> nodeShown_;  // Region::show for zones, and for nodes with several of them
    std::vector<std::vector<Match>> found_;    // for the nodes of the tree
    std::vector<Entry> entries_;               // ordered by colour
    struct Bin { float lo[3], hi[3]; int from, to; };
    std::vector<Bin> bins_;
    std::vector<int> usage_;                   // of every photo group
    int uses_ = 1;
    std::vector<int> depth_;                   // 0 except in deepest()
    std::vector<Placed> below_, above_;        // from the top to the bottom, and the other way round
};

Maker::Maker(const Context& c, const Snapshot& pieces, const std::vector<int>& group, const Subject* subject)
    : c_(c), pieces_(pieces), group_(group), field_(c, PIXELS, 1), w_(field_.w), h_(field_.h), n_((size_t)w_ * h_) {
    const Settings& s = c.s;
    const bool things = s.style == STYLE_OBJECTS;
    // Things stay whole. Areas are cut off at the lines, the more the more lines count.
    const bool zones = !things && s.lines >= .03f;
    rules_ = {4500, 450, things ? 700.f : 300.f, things ? 2000.f : 0.f, zones, zones ? 52 * std::pow(.23f, s.lines) : 1e9f, s.rangeY(), CHROMA * s.rangeC(), s.gainLo(), s.gainHi(),
              s.maxTilt * (float)M_PI / 180, ENLARGE * std::sqrt((float)n_ / 1e7f), s.mirror};
    state_.assign(n_, OPEN);
    error_.assign(n_, 0);
    if (subject)
        for (size_t i = 0; i < n_; i++)
            if (subject->d[(i / w_) * subject->h / h_ * subject->w + (i % w_) * subject->w / w_]) state_[i] |= SUBJECT;
    readPicture();
    readPieces();
}

void Maker::readPicture() {
    Level l{w_, h_, std::vector<uint32_t>(n_)};
    const Image::Plane planes[3] = {c_.target.y[0], c_.target.cb[0], c_.target.cr[0]};
    std::vector<float> v;
    for (int k = 0; k < 3; k++) {
        shrink(planes[k], field_.cw, field_.ch, w_, h_, v);
        for (size_t i = 0; i < n_; i++) l.px[i] |= (uint32_t)std::clamp(v[i] + .5f, 0.f, 255.f) << (8 * k);
    }
    levels_.push_back(std::move(l));
    while (levels_.back().w > 24 && levels_.back().h > 24) {
        const Level& a = levels_.back();
        Level b{a.w / 2, a.h / 2, {}};
        b.px.resize((size_t)b.w * b.h);
        for (int y = 0; y < b.h; y++)
            for (int x = 0; x < b.w; x++) {
                const uint32_t *p = &a.px[(size_t)2 * y * a.w + 2 * x], *q = p + a.w;
                uint32_t o = 0;
                for (int s = 0; s < 24; s += 8) o |= (((p[0] >> s & 255) + (p[1] >> s & 255) + (q[0] >> s & 255) + (q[1] >> s & 255) + 2) / 4) << s;
                b.px[(size_t)y * b.w + x] = o;
            }
        levels_.push_back(std::move(b));
    }
}

// Loads the pieces of the allowed photos and orders them by colour.
void Maker::readPieces() {
    struct Source { int photo, record, first; };
    std::vector<Source> sources;
    int total = 0;
    for (int photo : c_.photos) {
        const int record = pieces_.find(c_.store.photos()[photo].id);
        if (record < 0 || !pieces_.data(record)) continue;
        sources.push_back({photo, record, total});
        total += pieces_.photos()[record].tw;
    }
    std::vector<Entry> all(total);
    std::vector<uint16_t> bin(total);
    parallelFor((int)sources.size(), 256, [&](int b, int e, int) {
        for (int k = b; k < e; k++) {
            const Source& s = sources[k];
            for (int i = 0; i < pieces_.photos()[s.record].tw; i++) {
                Entry& o = all[s.first + i];
                o.photo = s.photo; o.group = group_[s.photo]; o.record = s.record; o.number = (uint16_t)i;
                const PieceInfo p = info(o);
                std::memcpy(o.cells, p.cells, sizeof o.cells);
                for (int c = 0; c < 3; c++) o.mean[c] = c ? CHROMA * ((float)p.mean[c] - 128) : (float)p.mean[c];
                const float energy = (float)p.spread * (float)p.spread;
                o.flaw = 500 * c_.s.lively * std::exp(-energy / 150) + .3f * energy + 300 * (1 - (float)p.quality / 255);
                o.axis = p.axis; o.stretch = p.stretch;
                bin[s.first + i] = (uint16_t)(p.mean[0] / 16 * 64 + std::clamp((p.mean[1] - 80) / 12, 0, 7) * 8 + std::clamp((p.mean[2] - 80) / 12, 0, 7));
            }
        }
    });
    std::vector<int> start(1025);
    for (uint16_t b : bin) start[b + 1]++;
    for (int b = 0; b < 1024; b++) {
        if (start[b + 1]) bins_.push_back({{1e9f, 1e9f, 1e9f}, {-1e9f, -1e9f, -1e9f}, start[b], start[b] + start[b + 1]});
        start[b + 1] += start[b];
    }
    entries_.resize(total);
    for (int i = 0; i < total; i++) entries_[start[bin[i]]++] = all[i];
    for (Bin& b : bins_)
        for (int i = b.from; i < b.to; i++)
            for (int c = 0; c < 3; c++) { b.lo[c] = std::min(b.lo[c], entries_[i].mean[c]); b.hi[c] = std::max(b.hi[c], entries_[i].mean[c]); }
    usage_.assign(c_.store.photos().size(), 0);
}

// In pixels of the photo in the index.
std::vector<Pt> Maker::outline(const Entry& e) const {
    const uint8_t* d = pieces_.data(e.record);
    size_t at = pieces_.photos()[e.record].tw * sizeof(PieceInfo);
    for (int k = 0; k < e.number; k++) at += (size_t)4 * d[k * sizeof(PieceInfo) + offsetof(PieceInfo, points)];
    const auto& p = c_.store.photos()[e.photo];
    std::vector<Pt> r(d[e.number * sizeof(PieceInfo) + offsetof(PieceInfo, points)]);
    for (Pt& v : r) {
        uint16_t f[2];
        std::memcpy(f, d + at, 4);
        at += 4;
        v = {(float)f[0] * (float)p.tw / 65535, (float)f[1] * (float)p.th / 65535};
    }
    return r;
}

// A piece is visible in the zones its region belongs to.
void Maker::readZones() {
    const size_t n = zone_.size();
    shown_.assign(*std::max_element(zone_.begin(), zone_.end()) + 1, {});
    for (size_t i = 0; i < n; i++) { auto& s = shown_[zone_[i]]; s.resize(n); s[i] = 1; }
    nodeZone_.assign(tree_.nodes.size(), -1);
    nodeShown_.assign(tree_.nodes.size(), {});
    for (size_t i = 0; i < tree_.nodes.size(); i++) {
        const auto& a = tree_.nodes[i];
        if (a.left < 0) { nodeZone_[i] = zone_[a.from]; continue; }
        if (nodeZone_[a.left] >= 0 && nodeZone_[a.left] == nodeZone_[a.right]) { nodeZone_[i] = nodeZone_[a.left]; continue; }
        nodeShown_[i].resize(n);
        const std::unordered_set<int> mine(zone_.begin() + a.from, zone_.begin() + a.to);
        for (size_t k = 0; k < n; k++) nodeShown_[i][k] = mine.count(zone_[k]) > 0;
    }
}

Region Maker::region(int node) const {
    const auto& a = tree_.nodes[node];
    Region r;
    r.x = a.x; r.y = a.y; r.area = r.size = a.area; r.from = a.from; r.to = a.to; r.part = a.part ? SUBJECT : 0;
    r.show = (nodeZone_[node] < 0 ? nodeShown_[node] : shown_[nodeZone_[node]]).data();
    colours(a, r.mean);
    direction(a.xx, a.yy, a.xy, r.axis, r.stretch);
    return r;
}

// Marks pixels of one zone as a region.
Region Maker::marked(const std::vector<int>& pixels) {
    Region r;
    r.marked = true; r.area = r.size = (float)pixels.size(); r.show = shown_[zone_[state_[pixels[0]] & RANK]].data(); r.part = state_[pixels[0]] & SUBJECT;
    for (int p : pixels) {
        state_[p] |= MARK;
        float c[3];
        unpack(levels_[0].px[p], c);
        for (int k = 0; k < 3; k++) r.mean[k] += c[k] / r.area;
        r.x += ((float)(p % w_) + .5f) / r.area; r.y += ((float)(p / w_) + .5f) / r.area;
    }
    float xx = 0, yy = 0, xy = 0;
    for (int p : pixels) { const float x = (float)(p % w_) + .5f - r.x, y = (float)(p / w_) + .5f - r.y; xx += x * x; yy += y * y; xy += x * y; }
    direction(xx, yy, xy, r.axis, r.stretch);
    return r;
}

// The pieces that fit a region best, at most one per photo. The first look compares a few bits that hold their shape.
std::vector<Match> Maker::scan(const Region& r, bool top, int keep) const {
    // The surroundings of the region, scaled as if its area was 1: 1 on the region, 2 on neighbouring ones, 0 hidden.
    const float unit = std::sqrt(r.area), step = EXTENT * unit / GRID;
    uint8_t role[GRID * GRID];
    for (int j = 0; j < GRID; j++) {
        const int y = (int)std::floor(r.y + ((float)j + .5f - GRID / 2) * step);
        for (int i = 0; i < GRID; i++) {
            const int x = (int)std::floor(r.x + ((float)i + .5f - GRID / 2) * step);
            const uint32_t s = x >= 0 && y >= 0 && x < w_ && y < h_ ? state_[(size_t)y * w_ + x] : 0;
            role[j * GRID + i] = !shows(r, s, top) ? 0 : in(r, s) ? 1 : 2;
        }
    }
    float tone[3][TONES * TONES], inside[TONES * TONES], outside[TONES * TONES];
    const float wide = EXTENT * unit / TONES;
    size_t level = 0;
    for (float t = wide; t > 1.5f && level + 1 < levels_.size(); t /= 2) level++;
    const Level& l = levels_[level];
    const float shrunk = 1.f / (float)(1 << level);
    for (int j = 0; j < TONES; j++)
        for (int i = 0; i < TONES; i++) {
            const int k = j * TONES + i, x = std::clamp((int)((r.x + ((float)i + .5f - TONES / 2) * wide) * shrunk), 0, l.w - 1);
            const int y = std::clamp((int)((r.y + ((float)j + .5f - TONES / 2) * wide) * shrunk), 0, l.h - 1);
            float c[3];
            unpack(l.px[(size_t)y * l.w + x], c);
            for (int p = 0; p < 3; p++) tone[p][k] = c[p];
            int a = 0, b = 0;
            for (int o : {0, 1, GRID, GRID + 1}) { const uint8_t e = role[2 * j * GRID + 2 * i + o]; a += e == 1; b += e == 2; }
            inside[k] = (float)a / 4; outside[k] = (float)b / 4;
        }

    struct Cells { uint64_t in[4], other[4]; };
    std::vector<Cells> cells(VARIANTS);
    std::vector<int> tries;  // the allowed turns, for both sides
    bool allowed[TURNS];
    for (int t = 0; t < TURNS * 2; t++) {
        allowed[t / 2] = turns((float)(t / 2) * STEP);
        if (!allowed[t / 2] || (t % 2 && !rules_.mirror)) continue;
        tries.push_back(t * SIZES);
        for (int v = t * SIZES; v < (t + 1) * SIZES; v++)
            for (int k = 0; k < 4; k++) {
                uint64_t a = 0, b = 0;
                for (int i = 0; i < 64; i++) { const uint64_t e = role[tables().cell[v][k * 64 + i]]; a |= (e & 1) << i; b |= (e >> 1) << i; }
                cells[v].in[k] = a; cells[v].other[k] = b;
            }
    }
    auto count = [](uint64_t v) { return __builtin_popcountll(v); };
    auto shape = [&](const Entry& e, int v) {
        const Cells& o = cells[v];
        int miss = 0, over = 0, unseen = 0;
        for (int k = 0; k < 4; k++) {
            miss += count(o.in[k] & ~e.cells[k]); over += count(o.other[k] & e.cells[k]);
            unseen += count(e.cells[k] & ~(o.in[k] | o.other[k]));
        }
        return WINDOW * WINDOW / (CELLS * CELLS) * SIZE[v % SIZES] *
               (rules_.hole * (float)miss + rules_.other * (float)over + r.hidden * rules_.unseen * (float)unseen);
    };
    // Ellipses of the same area cover each other the less, the more their stretch differs. Pieces do about the same.
    float differs[256];
    for (int s = 0; s < 256; s++) {
        const float q = std::max(32.f, (float)s) / 32 / r.stretch;
        differs[s] = (r.hidden < 1 ? 0 : .7f) * rules_.hole * (1 - 4 / (float)M_PI * std::atan(1 / std::sqrt(std::max(q, 1 / q))));
    }
    // Pieces of similar colour come first. The search ends when the colour alone costs more than what was found.
    std::vector<std::pair<float, int>> order;
    for (size_t b = 0; b < bins_.size(); b++) {
        float c[3];
        for (int k = 0; k < 3; k++) c[k] = std::clamp(r.mean[k], bins_[b].lo[k], bins_[b].hi[k]);
        order.push_back({rules_.colour(c, r.mean), (int)b});
    }
    std::sort(order.begin(), order.end());
    struct Rough {
        float cost; int entry, variant;
        bool operator<(const Rough& o) const { return cost < o.cost || (cost == o.cost && entry < o.entry); }
    };
    std::vector<Rough> best;
    float worst = 1e30f;
    const int axis = (int)std::lround(r.axis / (float)M_PI * 256);
    for (auto& [least, b] : order) {
        if (least > worst) break;
        for (int i = bins_[b].from; i < bins_[b].to; i++) {
            const Entry& e = entries_[i];
            const float base = rules_.colour(e.mean, r.mean) + e.flaw;
            if (base + differs[e.stretch] > worst || used(e)) continue;
            Rough a{1e30f, i, 0};
            auto attempt = [&](int v) { const float s = base + shape(e, v); if (s < a.cost) a = {s, i, v}; };
            if (r.stretch * (float)e.stretch / 32 > 1.7f) {
                // Long shapes have to point in the same direction.
                for (int side = 0; side <= (int)rules_.mirror; side++) {
                    const int t = (((side ? axis + e.axis : axis - e.axis) & 255) * TURNS + 256) / 512;
                    for (int u : {t % TURNS, (t + TURNS / 2) % TURNS}) if (allowed[u]) attempt((u * 2 + side) * SIZES);
                }
                if (a.cost > 1e29f) for (int side = 0; side <= (int)rules_.mirror; side++) attempt(side * SIZES);
            } else {
                for (int v : tries) attempt(v);
            }
            for (int v = a.variant, s = 1; s < SIZES; s++) attempt(v + s);
            if (a.cost >= worst) continue;
            best.push_back(a);
            std::push_heap(best.begin(), best.end());
            if ((int)best.size() > ROUGH) { std::pop_heap(best.begin(), best.end()); best.pop_back(); }
            if ((int)best.size() == ROUGH) worst = best[0].cost;
        }
    }

    std::vector<Match> close, out;
    for (const Rough& a : best) close.push_back(compare(r, a.entry, a.variant, tone, inside, outside));
    std::sort(close.begin(), close.end());
    std::unordered_set<int> seen;
    for (const Match& a : close) {
        if ((int)out.size() == keep) break;
        if (seen.insert(entries_[a.entry].group).second) out.push_back(a);
    }
    return out;
}

// The second look: compares the content too, and tries all sizes and the turns next to the one that was found.
Match Maker::compare(const Region& r, int entry, int variant, const float (*tone)[TONES * TONES], const float* inside, const float* outside) const {
    const Entry& e = entries_[entry];
    const Look<8> l = look<8>(e, info(e));
    Match m;
    m.entry = entry;
    const int turn = variant / (2 * SIZES), side = variant / SIZES % 2;
    for (int u : {turn, (turn + 1) % TURNS, (turn + TURNS - 1) % TURNS}) {
        if (u != turn && !turns((float)u * STEP)) continue;
        for (int s = 0; s < SIZES; s++) {
            const uint16_t* at = tables().tone[(u * 2 + side) * SIZES + s];
            v8f n{}, sy{}, st{}, yy{}, tt{}, yt{}, b1{}, bb{}, r1{}, rr{}, miss{}, over{};
            for (int k = 0; k < 64; k += 8) {
                v8f ty, tb, tr, a, b;
                for (int q = 0; q < 8; q++) {
                    const int g = at[k + q];
                    ty[q] = tone[0][g]; tb[q] = tone[1][g]; tr[q] = tone[2][g]; a[q] = inside[g]; b[q] = outside[g];
                }
                const v8f mask = load8(l.m + k), y = load8(l.y + k), db = load8(l.cb + k) - tb, dr = load8(l.cr + k) - tr, v = mask * (a + b);
                n += v; sy += v * y; st += v * ty; yy += v * y * y; tt += v * ty * ty; yt += v * y * ty;
                b1 += v * db; bb += v * db * db; r1 += v * dr; rr += v * dr * dr;
                miss += a * (1 - mask); over += b * mask;
            }
            const Sums z{sum8(n), sum8(sy), sum8(st), sum8(yy), sum8(tt), sum8(yt), sum8(b1), sum8(bb), sum8(r1), sum8(rr)};
            const float cost = r.area * (WINDOW * WINDOW * SIZE[s] / 64 * (z.error(rules_) + rules_.hole * sum8(miss) + rules_.other * sum8(over)) + e.flaw);
            if (cost < m.cost) m = {cost, entry, {r.x, r.y, r.side() * std::sqrt(SIZE[s]), std::remainder((float)u * STEP, FULL_TURN), side == 1}};
        }
    }
    return m;
}

template <int N> Look<N> Maker::look(const Entry& e, const PieceInfo& i) const {
    Look<N> l;
    float cb[N * N / 4], cr[N * N / 4];
    sampleGrid(c_.store.image(e.photo), i.x, i.y, i.side, 0, 0, i.side, N, N, l.y, cb, cr);
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            const int k = y / 2 * (N / 2) + x / 2;
            l.cb[y * N + x] = CHROMA * (cb[k] - 128); l.cr[y * N + x] = CHROMA * (cr[k] - 128);
        }
    if constexpr (N == 8) {
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++) l.m[y * 8 + x] = (float)__builtin_popcountll((e.cells[y / 2] >> (y % 2 * 32 + 2 * x)) & 0x30003) / 4;
    } else {
        std::vector<Pt> p = outline(e);
        for (Pt& v : p) v = {((v.x - i.x) / i.side + .5f) * N, ((v.y - i.y) / i.side + .5f) * N};
        const Coverage cover(p, 0, N, 0, N);
        std::fill_n(l.m, N * N, 0.f);
        for (int y = cover.y0; y < cover.y1; y++)
            for (int x = cover.x0; x < cover.x1; x++) l.m[y * N + x] = cover.row(y)[x - cover.x0];
    }
    return l;
}

// Calls each(index, state, colour, x, y) for N x N samples of a piece's window. The state is 0 outside of the picture.
template <int N, class F> inline void Maker::sample(const Place& p, F each) const {
    const float cell = p.side / N, c = std::cos(p.turn) * cell, s = std::sin(p.turn) * cell, m = p.mirror ? -1.f : 1.f;
    int level = 0;
    for (float t = cell; t > 1.5f && level + 1 < (int)levels_.size(); t /= 2) level++;
    const Level& l = levels_[level];
    for (int j = 0; j < N; j++) {
        const float b = (float)j + .5f - N / 2;
        for (int i = 0; i < N; i++) {
            const float a = m * ((float)i + .5f - N / 2), x = p.x + c * a - s * b, y = p.y + s * a + c * b;
            const int u = (int)x, v = (int)y;
            if (x < 0 || y < 0 || u >= w_ || v >= h_) each(j * N + i, 0u, 0u, x, y);
            else each(j * N + i, state_[(size_t)v * w_ + u], l.px[(size_t)std::min(v >> level, l.h - 1) * l.w + std::min(u >> level, l.w - 1)], x, y);
        }
    }
}

// Squared differences caused by a piece at a place: where it can be seen, and where it leaves the region empty.
template <int N> float Maker::judge(const Look<N>& l, const Region& r, const Place& p, bool top) const {
    Sums z;
    float covered = 0, other = 0, unseen = 0, spill = 0;
    sample<N>(p, [&](int i, uint32_t s, uint32_t px, float, float) {
        const float m = l.m[i];
        if (m <= 0) return;
        if (!shows(r, s, top)) { unseen += m; return; }
        (in(r, s) ? covered : other) += m;
        if ((s & SUBJECT) != r.part) spill += m;
        float t[3];
        unpack(px, t);
        const float y = l.y[i], b = l.cb[i] - t[1], q = l.cr[i] - t[2];
        z.n += m; z.y += m * y; z.t += m * t[0]; z.yy += m * y * y; z.tt += m * t[0] * t[0]; z.yt += m * y * t[0];
        z.b += m * b; z.bb += m * b * b; z.r += m * q; z.rr += m * q * q;
    });
    const float cell = p.side * p.side / (N * N);
    return cell * (z.error(rules_) + rules_.other * other + r.hidden * rules_.unseen * unseen + rules_.spill * spill) +
           rules_.hole * std::max(0.f, r.size - cell * covered);
}

// Moves, turns and scales a piece a little until nothing gets better.
void Maker::refine(Match& m, const Region& r, bool top) const {
    const Entry& e = entries_[m.entry];
    const PieceInfo i = info(e);
    const Look<16> rough = look<16>(e, i);
    const Look<32> fine = look<32>(e, i);
    std::mt19937 rng((unsigned)(e.photo * 31 + e.number));
    std::normal_distribution<float> d;
    m.place.side = std::min(m.place.side, i.side * rules_.enlarge);
    for (int s = 0; s < 4; s++) {
        const float by = (float)(8 >> s) / 8;
        auto cost = [&](const Place& p) { return s < 2 ? judge(rough, r, p, top) : judge(fine, r, p, top); };
        m.cost = cost(m.place);
        for (int k = 0; k < REFINE; k++) {
            Place p = m.place;
            p.x += d(rng) * p.side * .05f * by; p.y += d(rng) * p.side * .05f * by;
            p.side *= std::exp(d(rng) * .12f * by);
            p.turn = std::remainder(p.turn + d(rng) * .22f * by, FULL_TURN);
            if (rules_.tilt < 3.1f) p.turn = std::clamp(p.turn, -rules_.tilt, rules_.tilt);
            if (p.side > i.side * rules_.enlarge) continue;
            const float v = cost(p);
            if (v < m.cost) { m.cost = v; m.place = p; }
        }
    }
    m.cost += e.flaw * r.size;
}

// A constant and slopes describe how the colours differ, after the contrast has been adapted.
Recolor Maker::recolor(const Look<32>& l, const Match& m, const Region& r, bool top) const {
    struct Point { double w, u, v, y, d[3]; };
    std::vector<Point> p;
    double n = 0, u = 0, v = 0, y = 0, t = 0, yy = 0, yt = 0;
    sample<32>(m.place, [&](int i, uint32_t s, uint32_t px, float x, float z) {
        if (l.m[i] <= 0 || !shows(r, s, top)) return;
        float c[3];
        unpack(px, c);
        p.push_back({l.m[i], 2 * (x - r.x) / r.side(), 2 * (z - r.y) / r.side(), l.y[i], {c[0], c[1] - l.cb[i], c[2] - l.cr[i]}});
        const Point& q = p.back();
        n += q.w; u += q.w * q.u; v += q.w * q.v; y += q.w * q.y; t += q.w * q.d[0]; yy += q.w * q.y * q.y; yt += q.w * q.y * q.d[0];
    });
    Recolor k{1, 128, {}, {}, {}};
    if (n < 1) return k;
    u /= n; v /= n; y /= n; t /= n;
    k.meanY = (float)y;
    k.gain = (float)std::clamp((yt / n - y * t) / (yy / n - y * y + 1), (double)rules_.gainLo, (double)rules_.gainHi);
    double uu = 1e-3 * n, vv = 1e-3 * n, uv = 0, mean[3] = {}, du[3] = {}, dv[3] = {};
    for (Point& q : p) {
        q.d[0] -= k.gain * (q.y - y) + y;
        const double a = q.u - u, b = q.v - v;
        uu += q.w * a * a; vv += q.w * b * b; uv += q.w * a * b;
        for (int c = 0; c < 3; c++) { mean[c] += q.w * q.d[c] / n; du[c] += q.w * a * q.d[c]; dv[c] += q.w * b * q.d[c]; }
    }
    const double det = uu * vv - uv * uv;
    for (int c = 0; c < 3; c++) {
        const double range = c ? rules_.rangeC : rules_.rangeY, scale = c ? CHROMA : 1;
        const double sx = std::clamp((du[c] * vv - dv[c] * uv) / det, -range, range), sy = std::clamp((dv[c] * uu - du[c] * uv) / det, -range, range);
        k.slopeX[c] = (float)(sx / scale); k.slopeY[c] = (float)(sy / scale);
        k.shift[c] = (float)((std::clamp(mean[c], -range, range) - sx * u - sy * v) / scale);
    }
    return k;
}

// The tile of a region is the square around it. Offsets in the photo are M * R(-turn) * offsets in the picture / scale.
Candidate Maker::candidate(const Match& m, const Region& r, bool top) const {
    const Entry& e = entries_[m.entry];
    const PieceInfo i = info(e);
    const float k = m.place.side / i.side, c = std::cos(m.place.turn), s = std::sin(m.place.turn), x = (r.x - m.place.x) / k, y = (r.y - m.place.y) / k;
    Candidate a;
    a.photo = e.photo;
    a.xf = {i.x + (m.place.mirror ? -1.f : 1.f) * (c * x + s * y), i.y - s * x + c * y, r.side() / k, m.place.mirror ? m.place.turn : -m.place.turn, m.place.mirror};
    a.rc = recolor(look<32>(e, i), m, r, top);
    a.cost = m.cost / r.size;
    std::vector<Pt> o = outline(e);
    const auto& photo = c_.store.photos()[e.photo];
    for (Pt& v : o) v = {v.x / (float)photo.tw, v.y / (float)photo.th};
    a.cut = std::make_shared<const std::vector<Pt>>(std::move(o));
    return a;
}

// Places the piece that fits best, above everything else or below. Not if it costs more than the limit.
bool Maker::put(std::vector<Match> from, const Region& r, bool top, float limit) {
    from.erase(std::remove_if(from.begin(), from.end(), [&](const Match& m) { return used(entries_[m.entry]); }), from.end());
    if (from.empty()) return false;
    parallelFor((int)from.size(), 1, [&](int k, int, int) { refine(from[k], r, top); });
    std::sort(from.begin(), from.end());
    if (from[0].cost > limit) return false;
    Placed p{r, std::vector<Candidate>(from.size())};
    parallelFor((int)from.size(), 4, [&](int b, int e, int) { for (int k = b; k < e; k++) p.cands[k] = candidate(from[k], r, top); });

    // What the mosaic looks like now.
    const Place& at = from[0].place;
    const Entry& e = entries_[from[0].entry];
    const PieceInfo i = info(e);
    const Recolor& q = p.cands[0].rc;
    const Look<32> l = look<32>(e, i);
    usage_[e.group]++;
    const float k = at.side / i.side, c = std::cos(at.turn), s = std::sin(at.turn), m = at.mirror ? -1.f : 1.f;
    std::vector<Pt> o = outline(e);
    for (Pt& v : o) { const float a = m * (v.x - i.x) * k, b = (v.y - i.y) * k; v = {at.x + c * a - s * b, at.y + s * a + c * b}; }
    const Coverage cover(o, 0, h_, 0, w_);
    auto cell = [&](float v) { return std::clamp((int)((v / at.side + .5f) * 32), 0, 31); };
    for (int y = cover.y0; y < cover.y1; y++)
        for (int x = cover.x0; x < cover.x1; x++) {
            uint32_t& pixel = state_[(size_t)y * w_ + x];
            if (cover.row(y)[x - cover.x0] < .5f || !shows(r, pixel, top)) continue;
            pixel &= ~OPEN;
            const float a = (float)x + .5f - at.x, b = (float)y + .5f - at.y;
            const int g = cell(c * b - s * a) * 32 + cell(m * (c * a + s * b));
            const float u = 2 * ((float)x + .5f - r.x) / r.side(), v = 2 * ((float)y + .5f - r.y) / r.side();
            const float own[3] = {q.gain * (l.y[g] - q.meanY) + q.meanY, l.cb[g], l.cr[g]};
            float t[3], sum = 0;
            unpack(levels_[0].px[(size_t)y * w_ + x], t);
            for (int j = 0; j < 3; j++) { const float d = own[j] + (j ? CHROMA : 1) * (q.shift[j] + u * q.slopeX[j] + v * q.slopeY[j]) - t[j]; sum += d * d; }
            error_[(size_t)y * w_ + x] = sum;
        }
    (top ? above_ : below_).push_back(std::move(p));
    return true;
}

// Finds pieces for all segments of the tree that may get one.
bool Maker::search() {
    const float share = 1.f / (float)c_.s.tiles, smallest = std::max(.0004f, .06f * share) * (float)n_;
    found_.assign(tree_.nodes.size(), {});
    std::vector<int> todo;
    for (int i = 0; i < (int)tree_.nodes.size(); i++) {
        const auto& a = tree_.nodes[i];
        if (a.area >= smallest || (a.area >= .0004f * (float)n_ && focused(a))) todo.push_back(i);
    }
    std::sort(todo.begin(), todo.end(), [&](int a, int b) { return tree_.nodes[a].area > tree_.nodes[b].area; });
    return parallelFor((int)todo.size(), 1, [&](int i, int, int) { found_[todo[i]] = scan(region(todo[i]), false, KEEP); },
                       [&](float f) { return c_.progress("Searching the library", f); });
}

// What the best piece of every segment costs. Differences count more in important places, also if these are only a
// small part of a segment.
std::vector<double> Maker::prices() const {
    const auto& nodes = tree_.nodes;
    std::vector<int> leaf(zone_.size());
    std::vector<float> matter(zone_.size());
    for (size_t i = 0; i < nodes.size(); i++) {
        const auto& a = nodes[i];
        if (a.left < 0) { leaf[a.from] = (int)i; matter[a.from] = matters(a); }
    }
    std::vector<double> price(nodes.size(), 1e18);
    parallelFor((int)nodes.size(), 16, [&](int b, int e, int) {
        for (int i = b; i < e; i++) {
            if (found_[i].empty()) continue;
            const auto& a = nodes[i];
            const auto [low, high] = std::minmax_element(matter.begin() + a.from, matter.begin() + a.to);
            double all = 0, sum = 0;
            if (*low < *high) {
                // How much the piece differs on each superpixel.
                const Match& m = found_[i][0];
                const Region r = region(i);
                const Entry& o = entries_[m.entry];
                const PieceInfo p = info(o);
                const Look<16> l = look<16>(o, p);
                const Recolor q = recolor(look<32>(o, p), m, r, false);
                const float c = std::cos(m.place.turn), s = std::sin(m.place.turn);
                for (int k = a.from; k < a.to; k++) {
                    const auto& t = nodes[leaf[k]];
                    const float dx = t.x - m.place.x, dy = t.y - m.place.y, u = 2 * (t.x - r.x) / r.side(), v = 2 * (t.y - r.y) / r.side();
                    const int x = (int)std::floor(((m.place.mirror ? -1.f : 1.f) * (c * dx + s * dy) / m.place.side + .5f) * 16);
                    const int y = (int)std::floor(((c * dy - s * dx) / m.place.side + .5f) * 16), g = y * 16 + x;
                    float d = rules_.hole;
                    if (x >= 0 && y >= 0 && x < 16 && y < 16 && l.m[g] >= .5f) {
                        const float mine[3] = {q.gain * (l.y[g] - q.meanY) + q.meanY, l.cb[g], l.cr[g]};
                        float there[3];
                        colours(t, there);
                        d = 0;
                        for (int j = 0; j < 3; j++) { const float w = mine[j] + (j ? CHROMA : 1) * (q.shift[j] + u * q.slopeX[j] + v * q.slopeY[j]) - there[j]; d += w * w; }
                    }
                    all += t.area * d; sum += t.area * d * matter[k];
                }
            }
            price[i] = found_[i][0].cost * std::max<double>(matters(a), all > 0 ? sum / all : 1) * (a.part ? 2 : 1);
        }
    });
    return price;
}

// The best way to cut the picture up: a segment gets one piece, or its two halves are treated apart. A price for each
// piece leads to the wanted number.
std::vector<int> Maker::choose(int wanted) const {
    const auto& nodes = tree_.nodes;
    const std::vector<double> own = prices();
    std::vector<double> least(nodes.size());
    std::vector<int> cut, open;
    std::vector<char> split(nodes.size());
    auto best = [&](double price) {
        for (size_t i = 0; i < nodes.size(); i++) {
            const auto& a = nodes[i];
            const double whole = own[i] + price, two = a.left >= 0 ? least[a.left] + least[a.right] : found_[i].empty() ? .8 * rules_.hole * a.area : 1e18;
            split[i] = two < whole; least[i] = std::min(whole, two);
        }
        cut.clear();
        for (int i = 0; i < (int)nodes.size(); i++) if (nodes[i].parent < 0) open.push_back(i);
        while (!open.empty()) {
            const int i = open.back();
            open.pop_back();
            if (!split[i]) cut.push_back(i);
            else if (nodes[i].left >= 0) { open.push_back(nodes[i].right); open.push_back(nodes[i].left); }
        }
        return (int)cut.size() <= wanted;
    };
    if (!best(0)) {
        double low = 0, high = 2e4 * (double)n_;
        for (int k = 0; k < 40; k++) { const double middle = (low + high) / 2; (best(middle) ? high : low) = middle; }
        best(high);
    }
    std::sort(cut.begin(), cut.end(), [&](int a, int b) { return nodes[a].area > nodes[b].area; });
    return cut;
}

// The pixel of an area that is farthest from its edge, and how far.
int Maker::deepest(const std::vector<int>& pixels, int& middle) {
    depth_.resize(n_);
    for (int p : pixels) depth_[p] = -1;
    std::vector<int> ring, next;
    for (int p : pixels) {
        int inner = 0;
        beside(p, [&](int q) { inner += depth_[q] != 0; });
        if (inner < 4) ring.push_back(p);
    }
    for (int p : ring) depth_[p] = 1;
    int far = 1;
    middle = pixels[0];
    while (!ring.empty()) {
        middle = ring[0];
        far++;
        next.clear();
        for (int p : ring) beside(p, [&](int q) { if (depth_[q] < 0) { depth_[q] = far; next.push_back(q); } });
        ring.swap(next);
    }
    for (int p : pixels) depth_[p] = 0;
    return far;
}

// Looks for places that are still empty and puts pieces below what is there, starting with the largest gaps.
int Maker::fillGaps(size_t smallest, int most) {
    std::vector<std::vector<int>> gaps;
    std::vector<uint8_t> seen(n_);
    auto zone = [&](int p) { return zone_[state_[p] & RANK]; };
    for (int p = 0; p < (int)n_; p++) {
        if (seen[p] || !(state_[p] & OPEN)) continue;
        std::vector<int> g{p};
        seen[p] = 1;
        for (size_t i = 0; i < g.size(); i++)
            beside(g[i], [&](int q) { if (!seen[q] && state_[q] & OPEN && zone(q) == zone(p)) { seen[q] = 1; g.push_back(q); } });
        if (g.size() >= smallest) gaps.push_back(std::move(g));
    }
    std::sort(gaps.begin(), gaps.end(), [](auto& a, auto& b) { return a.size() > b.size(); });
    int filled = 0;
    const float wide = rules_.zones ? 1e9f : 2 * WIDE * std::sqrt((float)n_);  // zones get an underlay
    for (auto& g : gaps) {
        g.erase(std::remove_if(g.begin(), g.end(), [&](int p) { return !(state_[p] & OPEN); }), g.end());
        if (g.size() < smallest) continue;
        // The piece is meant for the surroundings of the point that is farthest from the edge of the gap.
        int middle;
        const float far = (float)deepest(g, middle);
        if (filled >= most && far < wide) continue;
        std::vector<int> near;
        for (int p : g) if (std::hypot((float)(p % w_ - middle % w_), (float)(p / w_ - middle / w_)) < 2.4f * far + 3) near.push_back(p);
        if (near.size() < smallest) continue;
        const Region r = marked(near);
        filled += put(scan(r, false, KEEP), r, false);
        for (int p : near) state_[p] &= ~MARK;
    }
    return filled;
}

// Puts large pieces below all others where these leave gaps. One serves all zones of similar colour.
void Maker::underlay() {
    const float wide = WIDE * std::sqrt((float)n_);
    struct Group { std::vector<int> all, open; std::vector<uint8_t> show; float mean[3]; };
    std::vector<Group> zones(shown_.size()), groups;
    for (int p = 0; p < (int)n_; p++) {
        Group& g = zones[zone_[state_[p] & RANK]];
        g.all.push_back(p);
        if (state_[p] & OPEN) g.open.push_back(p);
    }
    std::vector<int> order;
    for (size_t z = 0; z < zones.size(); z++) {
        Group& g = zones[z];
        int middle;
        if (g.open.empty() || (float)deepest(g.open, middle) < wide) continue;
        g.show = shown_[z];
        const Region r = marked(g.open);
        for (int p : g.open) state_[p] &= ~MARK;
        std::copy(r.mean, r.mean + 3, g.mean);
        order.push_back((int)z);
    }
    std::sort(order.begin(), order.end(), [&](int a, int b) { return zones[a].open.size() > zones[b].open.size(); });
    for (int z : order) {
        Group& g = zones[z];
        float least = 1000;
        Group* same = nullptr;
        for (Group& o : groups) { const float d = square(o.mean, g.mean); if (d < least) { least = d; same = &o; } }
        if (!same) { groups.push_back(std::move(g)); continue; }
        const float a = (float)same->open.size(), b = (float)g.open.size();
        for (int k = 0; k < 3; k++) same->mean[k] = (a * same->mean[k] + b * g.mean[k]) / (a + b);
        same->all.insert(same->all.end(), g.all.begin(), g.all.end());
        same->open.insert(same->open.end(), g.open.begin(), g.open.end());
        for (size_t k = 0; k < g.show.size(); k++) same->show[k] |= g.show[k];
    }
    for (Group& g : groups) {
        shown_.push_back(std::move(g.show));
        // The piece should be able to cover everything between the gaps, too.
        const Region whole = marked(g.all);
        for (int p : g.all) state_[p] &= ~MARK;
        Region r = marked(g.open);
        r.x = whole.x; r.y = whole.y; r.axis = whole.axis; r.stretch = whole.stretch;
        r.area = std::min(whole.area * 1.2f, .8f * (float)n_);
        r.hidden = .1f; r.show = shown_.back().data();
        put(scan(r, false, KEEP), r, false);
        for (int p : g.open) state_[p] &= ~MARK;
    }
}

// Puts small pieces on top where the mosaic still differs most from the picture.
void Maker::correct(int most, float smallest, float largest) {
    std::vector<char> done(tree_.nodes.size());
    std::vector<double> sum;
    float widest = 0;  // area of the largest important place
    for (auto& f : c_.s.focus) widest = std::max(widest, (float)M_PI * f.r * f.r * (float)w_ * (float)w_);
    const int limit = std::max(most, OWN * (int)c_.s.focus.size());
    for (int count = 0; count < limit;) {
        sum.assign(zone_.size() + 1, 0);
        for (size_t i = 0; i < n_; i++) sum[(state_[i] & RANK) + 1] += state_[i] & OPEN ? EMPTY : error_[i];
        for (size_t i = 1; i < sum.size(); i++) sum[i] += sum[i - 1];
        int worst = -1;
        double much = 0;
        for (size_t i = 0; i < tree_.nodes.size(); i++) {
            const auto& a = tree_.nodes[i];
            if (done[i] || found_[i].empty()) continue;
            if (focused(a) ? a.area > std::max(largest, widest) : count >= most || a.area < smallest || a.area > largest) continue;
            const double e = (sum[a.to] - sum[a.from]) / a.area - WRONG, v = e * std::sqrt(a.area) * matters(a);
            if (e > 0 && v > much) { much = v; worst = (int)i; }
        }
        if (worst < 0) break;
        done[worst] = 1;
        const auto& a = tree_.nodes[worst];
        count += put(found_[worst], region(worst), true, (float)(sum[a.to] - sum[a.from]) - .5f * WRONG * a.area);
    }
}

bool Maker::run(Result& result) {
    const int total = c_.s.tiles;
    const float share = 1.f / (float)total;
    std::unordered_set<int> groups;
    for (const Entry& e : entries_) groups.insert(e.group);
    if (groups.empty()) { result.error = rules_.zones ? "There are no segments in these photos" : "No objects have been found in these photos yet"; return true; }
    uses_ = std::max(c_.s.maxUses, (int)((float)total * 3 / (float)groups.size()) + 1);

    Planes smooth(w_, h_);
    for (int k = 0; k < 3; k++) smooth.c[k] = field_.c[k];
    std::vector<uint8_t> part(n_);
    for (size_t i = 0; i < n_; i++) part[i] = (state_[i] & SUBJECT) != 0;
    tree_ = segmentTree(smooth, SUPERPIXELS, std::min(1.f, share * (1 + 6 * c_.s.variation)), part.data());
    zone_ = findZones(tree_, smooth, rules_.strong, .0004f * (float)n_);
    readZones();
    for (size_t i = 0; i < n_; i++) state_[i] |= (uint32_t)tree_.rank[i];
    if (!search()) return false;

    const std::vector<int> cut = choose(std::max(1, (int)std::lround((float)total * MAIN)));
    for (size_t i = 0; i < cut.size(); i++) {
        if (!c_.progress("Placing the pieces", .9f * (float)i / (float)cut.size())) return false;
        const Region r = region(cut[i]);
        std::vector<Match>& m = found_[cut[i]];
        const auto left = std::count_if(m.begin(), m.end(), [&](const Match& a) { return !used(entries_[a.entry]); });
        put(left < KEEP / 2 ? scan(r, false, KEEP) : m, r, false);
    }
    // Without an underlay even small gaps have to be filled.
    const size_t smallest = (size_t)(std::clamp(.15f * share, .0004f, rules_.zones ? 1.f : .001f) * (float)n_);
    for (int k = 0; k < 6; k++) {
        if (!c_.progress("Placing the pieces", .9f + .02f * (float)k)) return false;
        if (!fillGaps(smallest, (int)std::lround((float)total * GAPS) - (int)below_.size())) break;
    }
    if (rules_.zones) underlay();
    correct(total - (int)below_.size(), std::max(.0002f, .03f * share) * (float)n_, .5f * share * (float)n_);

    // Pieces that aren't visible everywhere get the outline of where they are.
    std::vector<const Placed*> order;
    for (size_t i = below_.size(); i-- > 0;) order.push_back(&below_[i]);
    for (auto& p : above_) order.push_back(&p);
    std::unordered_map<const uint8_t*, std::vector<Pt>> limits;
    for (auto* p : order) if (std::count(p->region.show, p->region.show + zone_.size(), 0)) limits[p->region.show];
    std::vector<std::pair<const uint8_t* const, std::vector<Pt>>*> todo;
    for (auto& l : limits) todo.push_back(&l);
    parallelFor((int)todo.size(), 1, [&](int i, int, int) {
        todo[i]->second = traceRegion(w_, h_, [&](size_t p) { return todo[i]->first[tree_.rank[p]] != 0; }, .7f, .3f);
        for (Pt& v : todo[i]->second) v = {v.x * field_.k, v.y * field_.k};
    });
    for (size_t i = 0; i < order.size(); i++) {
        const Region& r = order[i]->region;
        TileResult t{{r.x * field_.k, r.y * field_.k, r.side() * field_.k, r.side() * field_.k, 0, {}, (int)i, {}}, order[i]->cands};
        const auto l = limits.find(r.show);
        if (l != limits.end()) t.tile.poly = l->second;
        result.tiles.push_back(std::move(t));
    }
    return true;
}

}  // namespace

bool cutouts(const Context& c, const Snapshot& pieces, const std::vector<int>& group, const Subject* subject, Result& r) {
    return Maker(c, pieces, group, subject).run(r);
}

}  // namespace mosaic
