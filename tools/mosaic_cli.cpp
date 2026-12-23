// Desktop harness for the engine.
//   mosaic_cli index STORE RAW          RAW: repeated {int64 id, int32 w, int32 h, w*h ARGB}
//   mosaic_cli areas STORE PIECES       finds the areas of all photos for style=4, which looks for them in STORE.areas
//   mosaic_cli objects STORE PIECES RAW MODEL  finds the things in the photos of RAW for style=5, which looks for them in
//                                       STORE.objects. MODEL: app/src/main/assets/objects.bin
//   mosaic_cli run STORE TARGET OUT.json [key=value ...]    TARGET: {int32 w, int32 h, w*h ARGB}
//     sketch=WIDTH also writes OUT.json.raw, drawn from the index: {int32 w, int32 h, w*h ARGB}
//     bare=1 shows the gaps between the tiles in pink
//     model=MODEL finds the main thing in the target first, for style=5
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include "../app/src/main/cpp/objects.h"
#include "../app/src/main/cpp/renderer.h"
using namespace mosaic;

static std::vector<char> file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    PhotoStore store(argv[2]);
    auto t0 = std::chrono::steady_clock::now();
    auto sec = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    if (!strcmp(argv[1], "areas")) {
        remove(argv[3]);
        PhotoStore out(argv[3], PhotoStore::PIECES);
        const auto s = store.snapshot();
        std::vector<int64_t> ids;
        for (auto& p : s->photos()) ids.push_back(p.id);
        updateAreas(*s, out, ids, nullptr);
        int pieces = 0;
        for (auto& p : out.snapshot()->photos()) pieces += p.tw;
        printf("%d pieces from %zu photos in %.1fs\n", pieces, s->photos().size(), sec());
        return 0;
    }
    std::ifstream in(argv[!strcmp(argv[1], "objects") ? 4 : 3], std::ios::binary);
    if (!strcmp(argv[1], "objects")) {
        remove(argv[3]);
        PhotoStore out(argv[3], PhotoStore::PIECES);
        const auto s = store.snapshot();
        const std::vector<char> model = file(argv[5]);
        const ObjectFinder finder((const uint8_t*)model.data(), model.size());
        if (!finder.ok()) { printf("bad model\n"); return 1; }
        std::mutex mu;
        std::atomic<int> photos{0}, pieces{0};
        std::vector<std::thread> threads;
        for (unsigned k = 0; k < std::thread::hardware_concurrency(); k++) threads.emplace_back([&] {
            int64_t id; int32_t d[2];
            std::vector<uint32_t> px;
            while (true) {
                {
                    std::lock_guard<std::mutex> lock(mu);
                    if (!in.read((char*)&id, 8) || !in.read((char*)d, 8)) return;
                    px.resize((size_t)d[0] * d[1]);
                    in.read((char*)px.data(), px.size() * 4);
                }
                const PackedPieces p = packPieces(s->image(s->find(id)), finder.find(px.data(), d[0], d[1]));
                out.add(id, 0, p);
                photos++; pieces += p.count;
            }
        });
        for (auto& t : threads) t.join();
        printf("%d objects from %d photos in %.1fs\n", pieces.load(), photos.load(), sec());
        return 0;
    }
    if (!strcmp(argv[1], "index")) {
        int64_t id; int32_t d[2];
        std::vector<uint32_t> px;
        while (in.read((char*)&id, 8) && in.read((char*)d, 8)) {
            px.resize((size_t)d[0] * d[1]);
            in.read((char*)px.data(), px.size() * 4);
            store.add(id, 0, px.data(), d[0], d[1]);
        }
        printf("%zu photos\n", store.snapshot()->photos().size());
        return 0;
    }
    int32_t d[2];
    in.read((char*)d, 8);
    std::vector<uint32_t> px((size_t)d[0] * d[1]);
    in.read((char*)px.data(), px.size() * 4);
    Settings s;
    int limit = 0, sketch = 0, bare = 0;
    Subject subject{{}, 0, 0};
    for (int i = 5; i < argc; i++) {
        char k[32]; float v;
        if (!strncmp(argv[i], "model=", 6)) {
            const std::vector<char> model = file(argv[i] + 6);
            subject = ObjectFinder((const uint8_t*)model.data(), model.size()).subject(px.data(), d[0], d[1]);
            continue;
        }
        if (sscanf(argv[i], "%31[^=]=%f", k, &v) != 2) continue;
        std::string n = k;
        if (n == "tiles") s.tiles = (int)v; else if (n == "recolor") s.recolor = v; else if (n == "lines") s.lines = v;
        else if (n == "tilt") s.maxTilt = v; else if (n == "variation") s.variation = v; else if (n == "mirror") s.mirror = v > 0;
        else if (n == "uses") s.maxUses = (int)v; else if (n == "zoom") s.zoom = v; else if (n == "style") s.style = (int)v;
        else if (n == "lively") s.lively = v; else if (n == "whole") s.whole = v; else if (n == "fx") s.focus.push_back({v, 0, .1f});
        else if (n == "fy") s.focus.back().y = v; else if (n == "fr") s.focus.back().r = v;
        else if (n == "limit") limit = (int)v; else if (n == "own") s.own = (int)v; else if (n == "sketch") sketch = (int)v; else if (n == "bare") bare = (int)v; else { printf("unknown %s\n", k); return 1; }
    }
    const auto index = store.snapshot();
    std::unordered_set<int64_t> allowed;
    for (auto& p : index->photos()) if (!limit || (int)allowed.size() < limit) allowed.insert(p.id);
    PhotoStore cuts(std::string(argv[2]) + (s.style == STYLE_OBJECTS ? ".objects" : ".areas"), PhotoStore::PIECES);
    const auto pieces = s.style >= STYLE_SEGMENTS ? cuts.snapshot() : nullptr;
    t0 = std::chrono::steady_clock::now();
    std::string last; double began = 0;
    Result r = generate(*index, px.data(), d[0], d[1], s, &allowed, [&](const char* st, float) {
        if (last != st) { if (!last.empty()) printf("  %-26s %.2fs\n", last.c_str(), sec() - began); last = st; began = sec(); }
        return true;
    }, pieces.get(), subject.w ? &subject : nullptr);
    printf("  %-26s %.2fs\n", last.c_str(), sec() - began);
    double cost = 0, area = 0;
    std::unordered_map<int, int> uses; int most = 0;
    for (auto& t : r.tiles) {
        double a = t.tile.w * t.tile.h; cost += a * t.cands[0].cost; area += a;
        most = std::max(most, ++uses[t.cands[0].photo]);
    }
    const double total = sec();
    // How much of the picture no tile covers.
    const int32_t probe[2] = {400, (int32_t)((int64_t)400 * d[1] / d[0])};
    std::vector<uint32_t> cover((size_t)probe[0] * probe[1]);
    for (auto& t : r.tiles)
        drawTile({cover.data(), 0, 0, probe[0], probe[1], 400.f}, place(r, t.tile, t.cands[0], *index), (const Pixels*)nullptr, s.style >= STYLE_COLLAGE);
    double open = 0;
    for (uint32_t px : cover) open += 1 - (px >> 24) / 255.;
    printf("total %.2fs tiles=%zu error=%.1f distinct=%zu maxuse=%d open=%.2f%% %s\n", total, r.tiles.size(), cost / std::max(1., area),
           uses.size(), most, 100 * open / (double)cover.size(), r.error.c_str());
    std::ofstream(argv[4]) << toJson(r, *index);
    if (sketch) {
        int32_t size[2] = {sketch, (int32_t)((int64_t)sketch * d[1] / d[0])};
        std::vector<uint32_t> out((size_t)size[0] * size[1]);
        began = sec();
        if (bare) std::fill(out.begin(), out.end(), 0xffff00ff);
        else if (!r.ground.empty()) {
            const Pixels ground{r.ground.data(), r.groundW, r.groundH};
            const float a = (float)d[1] / (float)d[0];
            drawTile({out.data(), 0, 0, size[0], size[1], (float)sketch}, {.5f, a / 2, 1, a, 0, .5f, .5f, 1, 0, false, {1, 128, {}, {}, {}}, {}, {}}, &ground, false);
        }
        for (auto& t : r.tiles)
            drawTile({out.data(), 0, 0, size[0], size[1], (float)sketch}, place(r, t.tile, t.cands[0], *index), index->image(t.cands[0].photo),
                     s.style >= STYLE_COLLAGE);
        printf("sketch %.1f ms\n", (sec() - began) * 1000);
        std::ofstream f(std::string(argv[4]) + ".raw", std::ios::binary);
        f.write((char*)size, 8); f.write((char*)out.data(), (std::streamsize)out.size() * 4);
    }
    return r.error.empty() ? 0 : 2;
}
