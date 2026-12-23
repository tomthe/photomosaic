#include "coverage.h"
#include "pieces.h"
#include "segments.h"

namespace mosaic {

void direction(float xx, float yy, float xy, float& axis, float& stretch) {
    axis = .5f * std::atan2(2 * xy, xx - yy);
    const float mean = (xx + yy) / 2, d = std::hypot((xx - yy) / 2, xy);
    stretch = std::sqrt((mean + d) / std::max(1e-3f, mean - d));
}

namespace {

constexpr int MOST_AREAS = 12;
constexpr size_t MOST_POINTS = 160;

bool describe(const Image& im, const std::vector<Pt>& outline, PieceInfo& r) {
    std::vector<Pt> p(outline);
    for (Pt& v : p) v = {v.x * (float)im.w, v.y * (float)im.h};
    const Coverage cover(p, 0, im.h, 0, im.w);
    const int x0 = cover.x0, x1 = cover.x1;
    float n = 0, x = 0, y = 0;
    for (int j = cover.y0; j < cover.y1; j++)
        for (int i = x0; i < x1; i++) { const float c = cover.row(j)[i - cover.x0]; n += c; x += c * ((float)i + .5f); y += c * ((float)j + .5f); }
    if (n < 8) return false;
    x /= n; y /= n;
    float xx = 0, yy = 0, xy = 0, luma = 0, square = 0, cb = 0, cr = 0;
    for (int j = cover.y0; j < cover.y1; j++)
        for (int i = x0; i < x1; i++) {
            const float c = cover.row(j)[i - cover.x0], u = (float)i + .5f - x, v = (float)j + .5f - y, l = im.y[0].d[j * im.w + i];
            xx += c * u * u; yy += c * v * v; xy += c * u * v; luma += c * l; square += c * l * l;
            cb += c * im.cb[0].d[j / 2 * im.cb[0].w + i / 2]; cr += c * im.cr[0].d[j / 2 * im.cr[0].w + i / 2];
        }
    luma /= n;
    r.x = x; r.y = y; r.side = WINDOW * std::sqrt(n);
    auto byte = [](float v) { return (uint8_t)std::clamp(v + .5f, 0.f, 255.f); };
    r.mean[0] = byte(luma); r.mean[1] = byte(cb / n); r.mean[2] = byte(cr / n);
    r.spread = byte(std::sqrt(std::max(0.f, square / n - luma * luma)));
    float axis, stretch;
    direction(xx, yy, xy, axis, stretch);
    r.axis = (uint8_t)(int)std::lround(axis / (float)M_PI * 256); r.stretch = byte(stretch * 32);
    std::memset(r.cells, 0, sizeof r.cells);
    const float cell = r.side / CELLS;
    float inside = 0;
    for (int j = 0; j < CELLS; j++)
        for (int i = 0; i < CELLS; i++) {
            float sum = 0;
            for (float b : {.25f, .75f})
                for (float a : {.25f, .75f}) {
                    const int u = (int)std::floor(x - r.side / 2 + ((float)i + a) * cell), v = (int)std::floor(y - r.side / 2 + ((float)j + b) * cell);
                    if (u >= x0 && u < x1 && v >= cover.y0 && v < cover.y1) sum += cover.row(v)[u - cover.x0];
                }
            if (sum >= 2) r.cells[(j * CELLS + i) / 8] |= (uint8_t)(1 << (i & 7));
            inside += sum / 4;
        }
    // Long and thin shapes don't fit into their window.
    return inside * cell * cell > .85f * n;
}

}  // namespace

std::vector<Piece> findAreas(const Image& photo) {
    const Planes planes(photo);
    const SegmentTree t = segmentTree(planes, 400);
    const float all = (float)planes.w * (float)planes.h;
    // The best areas have a clear outline all around, are of one kind inside, and don't continue on the other side.
    struct Pick { float quality; int node; };
    std::vector<Pick> picks, kept;
    for (int i = 0; i < (int)t.nodes.size(); i++) {
        const auto& a = t.nodes[i];
        if (a.area < .02f * all || a.area > .85f * all || a.outline < 1 || a.parent < 0) continue;
        const float clear = a.contrast / (.6f * a.inside + 5), apart = std::min(1.f, t.nodes[a.parent].split / (a.inside + 8));
        picks.push_back({clear * apart * std::pow(a.area / all, .1f), i});
    }
    std::sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) { return a.quality > b.quality || (a.quality == b.quality && a.node < b.node); });
    std::vector<Piece> r;
    for (const Pick& p : picks) {
        const auto& a = t.nodes[p.node];
        const bool known = std::any_of(kept.begin(), kept.end(), [&](const Pick& o) {
            const auto& b = t.nodes[o.node];
            const bool nested = (a.from >= b.from && a.to <= b.to) || (b.from >= a.from && b.to <= a.to);
            return nested && std::min(a.area, b.area) > .75f * std::max(a.area, b.area);
        });
        if (known) continue;
        kept.push_back(p);
        size_t first = 0;
        while (!t.contains(p.node, first)) first++;
        std::vector<Pt> o = traceOutline(t.w, t.h, (int)(first % t.w), (int)(first / t.w), [&](size_t i) { return t.contains(p.node, i); });
        o = simplifyOutline(smoothOutline(o), .4f);
        for (Pt& v : o) v = {v.x / (float)t.w, v.y / (float)t.h};
        r.push_back({std::move(o), std::min(1.f, p.quality / 3)});
        if ((int)r.size() == MOST_AREAS) break;
    }
    return r;
}

bool updateAreas(const Snapshot& pictures, PhotoStore& areas, const std::vector<int64_t>& ids, const Progress& progress) {
    const auto known = areas.snapshot();
    std::vector<int> todo;
    for (int64_t id : ids) {
        const int i = pictures.find(id), k = known->find(id);
        if (i >= 0 && (k < 0 || known->photos()[k].mtime != pictures.photos()[i].mtime)) todo.push_back(i);
    }
    if (todo.empty()) return true;
    const float before = (float)(ids.size() - todo.size()) / (float)ids.size();
    return parallelFor((int)todo.size(), 8, [&](int b, int e, int) {
        for (int k = b; k < e; k++) {
            const auto& p = pictures.photos()[todo[k]];
            const Image im = pictures.image(todo[k]);
            areas.add(p.id, p.mtime, im.w ? packPieces(im, findAreas(im)) : PackedPieces{});
        }
    }, [&](float f) { return !progress || progress("Finding segments", before + (1 - before) * f); });
}

PackedPieces packPieces(const Image& photo, const std::vector<Piece>& pieces) {
    PackedPieces r;
    std::vector<uint16_t> points;
    if (photo.w)
        for (const Piece& p : pieces) {
            std::vector<Pt> o = p.outline;
            for (float tolerance = .001f; o.size() > MOST_POINTS; tolerance *= 1.4f) o = simplifyOutline(o, tolerance);
            PieceInfo i{};
            if (o.size() < 3 || !describe(photo, o, i)) continue;
            i.quality = (uint8_t)std::lround(p.quality * 255); i.points = (uint8_t)o.size();
            r.data.insert(r.data.end(), (const uint8_t*)&i, (const uint8_t*)(&i + 1));
            for (Pt v : o)
                for (float c : {v.x, v.y}) points.push_back((uint16_t)std::lround(std::clamp(c, 0.f, 1.f) * 65535));
            r.count++;
        }
    r.data.insert(r.data.end(), (const uint8_t*)points.data(), (const uint8_t*)(points.data() + points.size()));
    return r;
}

}  // namespace mosaic
