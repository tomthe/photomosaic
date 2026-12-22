// Desktop harness for the engine.
//   mosaic_cli index STORE RAW          RAW: repeated {int64 id, int32 w, int32 h, w*h ARGB}
//   mosaic_cli run STORE TARGET OUT.json [key=value ...]    TARGET: {int32 w, int32 h, w*h ARGB}
//     sketch=WIDTH also writes OUT.json.raw, drawn from the index: {int32 w, int32 h, w*h ARGB}
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include "../app/src/main/cpp/renderer.h"
using namespace mosaic;

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    PhotoStore store(argv[2]);
    std::ifstream in(argv[3], std::ios::binary);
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
    int limit = 0, sketch = 0;
    for (int i = 5; i < argc; i++) {
        char k[32]; float v;
        if (sscanf(argv[i], "%31[^=]=%f", k, &v) != 2) continue;
        std::string n = k;
        if (n == "tiles") s.tiles = (int)v; else if (n == "recolor") s.recolor = v; else if (n == "lines") s.lines = v;
        else if (n == "tilt") s.maxTilt = v; else if (n == "variation") s.variation = v; else if (n == "mirror") s.mirror = v > 0;
        else if (n == "uses") s.maxUses = (int)v; else if (n == "zoom") s.zoom = v; else if (n == "style") s.style = (int)v;
        else if (n == "lively") s.lively = v; else if (n == "whole") s.whole = v; else if (n == "fx") s.focus.push_back({v, 0, .1f});
        else if (n == "fy") s.focus.back().y = v; else if (n == "fr") s.focus.back().r = v;
        else if (n == "limit") limit = (int)v; else if (n == "sketch") sketch = (int)v; else { printf("unknown %s\n", k); return 1; }
    }
    const auto index = store.snapshot();
    std::unordered_set<int64_t> allowed;
    for (auto& p : index->photos()) if (!limit || (int)allowed.size() < limit) allowed.insert(p.id);
    auto t0 = std::chrono::steady_clock::now();
    auto sec = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    std::string last; double began = 0;
    Result r = generate(*index, px.data(), d[0], d[1], s, &allowed, [&](const char* st, float) {
        if (last != st) { if (!last.empty()) printf("  %-26s %.2fs\n", last.c_str(), sec() - began); last = st; began = sec(); }
        return true;
    });
    printf("  %-26s %.2fs\n", last.c_str(), sec() - began);
    double cost = 0, area = 0;
    std::unordered_map<int, int> uses; int most = 0;
    for (auto& t : r.tiles) {
        double a = t.tile.w * t.tile.h; cost += a * t.cands[0].cost; area += a;
        most = std::max(most, ++uses[t.cands[0].photo]);
    }
    printf("total %.2fs tiles=%zu error=%.1f distinct=%zu maxuse=%d %s\n", sec(), r.tiles.size(), cost / std::max(1., area),
           uses.size(), most, r.error.c_str());
    std::ofstream(argv[4]) << toJson(r, *index);
    if (sketch) {
        int32_t size[2] = {sketch, (int32_t)((int64_t)sketch * d[1] / d[0])};
        std::vector<uint32_t> out((size_t)size[0] * size[1]);
        began = sec();
        for (auto& t : r.tiles)
            drawTile({out.data(), 0, 0, size[0], size[1], (float)sketch}, place(r, t.tile, t.cands[0], *index), index->image(t.cands[0].photo),
                     s.style == STYLE_COLLAGE);
        printf("sketch %.1f ms\n", (sec() - began) * 1000);
        std::ofstream f(std::string(argv[4]) + ".raw", std::ios::binary);
        f.write((char*)size, 8); f.write((char*)out.data(), (std::streamsize)out.size() * 4);
    }
    return r.error.empty() ? 0 : 2;
}
