#include "objects.h"
#include "segments.h"

namespace mosaic {

namespace {

// Resizes with a triangle filter that gets wider when the picture gets smaller. There are n values per pixel.
std::vector<float> resize(const std::vector<float>& in, int w, int h, int W, int H, int n) {
    struct Part { int from, to; std::vector<float> weight; };
    auto parts = [](int size, int wanted) {
        const float step = (float)size / (float)wanted, wide = std::max(1.f, step);
        std::vector<Part> r(wanted);
        for (int i = 0; i < wanted; i++) {
            const float c = ((float)i + .5f) * step;
            Part& p = r[i];
            p.from = std::max(0, (int)(c - wide + .5f)); p.to = std::min(size, (int)(c + wide + .5f));
            float sum = 0;
            for (int k = p.from; k < p.to; k++) { p.weight.push_back(std::max(0.f, 1 - std::fabs((float)k + .5f - c) / wide)); sum += p.weight.back(); }
            for (float& v : p.weight) v /= sum;
        }
        return r;
    };
    const std::vector<Part> across = parts(w, W), down = parts(h, H);
    std::vector<float> rows((size_t)W * h * n), out((size_t)W * H * n);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < W; x++)
            for (int k = across[x].from; k < across[x].to; k++)
                for (int c = 0; c < n; c++) rows[((size_t)y * W + x) * n + c] += across[x].weight[k - across[x].from] * in[((size_t)y * w + k) * n + c];
    for (int y = 0; y < H; y++)
        for (int k = down[y].from; k < down[y].to; k++) {
            const float f = down[y].weight[k - down[y].from], *p = &rows[(size_t)k * W * n];
            float* o = &out[(size_t)y * W * n];
            for (int x = 0; x < W * n; x++) o[x] += f * p[x];
        }
    return out;
}

// Mean of the square of 2 r + 1 pixels around each pixel.
std::vector<float> mean(const std::vector<float>& in, int w, int h, int r) {
    std::vector<float> rows(in.size()), out(in.size());
    const float k = 1 / (float)(2 * r + 1);
    for (int y = 0; y < h; y++) {
        const float* p = &in[(size_t)y * w];
        double sum = 0;
        for (int x = -r; x <= r; x++) sum += p[std::clamp(x, 0, w - 1)];
        for (int x = 0; x < w; x++) { rows[(size_t)y * w + x] = (float)sum * k; sum += p[std::min(x + r + 1, w - 1)] - p[std::max(x - r, 0)]; }
    }
    std::vector<double> sum(w);
    auto row = [&](int y) { return &rows[(size_t)std::clamp(y, 0, h - 1) * w]; };
    for (int y = -r; y <= r; y++) for (int x = 0; x < w; x++) sum[x] += row(y)[x];
    for (int y = 0; y < h; y++) {
        const float *add = row(y + r + 1), *drop = row(y - r);
        for (int x = 0; x < w; x++) { out[(size_t)y * w + x] = (float)sum[x] * k; sum[x] += add[x] - drop[x]; }
    }
    return out;
}

// Steps to the nearest marked pixel, up to 255.
std::vector<uint8_t> distance(const std::vector<uint8_t>& marked, int w) {
    std::vector<uint8_t> d(marked.size());
    auto near = [&](size_t p, bool there, size_t q) { if (there && d[q] < d[p]) d[p] = (uint8_t)(d[q] + 1); };
    for (size_t p = 0; p < d.size(); p++) { d[p] = marked[p] ? 0 : 255; near(p, p % w > 0, p - 1); near(p, p >= (size_t)w, p - w); }
    for (size_t p = d.size(); p-- > 0;) { near(p, (int)(p % w) < w - 1, p + 1); near(p, p + w < d.size(), p + w); }
    return d;
}

// Marks what is connected with the pixels in open, starting with them.
template <class F> size_t fill(std::vector<size_t> open, int w, size_t n, std::vector<uint8_t>& mark, F&& inside) {
    size_t count = open.size();
    for (size_t p : open) mark[p] = 1;
    while (!open.empty()) {
        const size_t p = open.back();
        open.pop_back();
        auto go = [&](bool there, size_t q) { if (there && !mark[q] && inside(q)) { mark[q] = 1; count++; open.push_back(q); } };
        go(p % w > 0, p - 1); go((int)(p % w) < w - 1, p + 1); go(p >= (size_t)w, p - w); go(p + w < n, p + w);
    }
    return count;
}

}  // namespace

ObjectFinder::Belief ObjectFinder::look(const uint32_t* argb, int w, int h, int threads) const {
    const size_t n = (size_t)w * h;
    std::vector<float> rgb(3 * n), guide(n);
    for (size_t i = 0; i < n; i++) {
        const float r = (float)(argb[i] >> 16 & 255), g = (float)(argb[i] >> 8 & 255), b = (float)(argb[i] & 255);
        rgb[3 * i] = r; rgb[3 * i + 1] = g; rgb[3 * i + 2] = b;
        guide[i] = (.299f * r + .587f * g + .114f * b) / 255;
    }
    // The input that the network was trained with.
    std::vector<float> in = resize(rgb, w, h, Network::SIZE, Network::SIZE, 3);
    const float most = std::max(1e-6f, *std::max_element(in.begin(), in.end())), middle[3] = {.485f, .456f, .406f}, range[3] = {.229f, .224f, .225f};
    for (size_t i = 0; i < in.size(); i++) in[i] = (in[i] / most - middle[i % 3]) / range[i % 3];
    Belief r;
    r.rough = resize(net_.run(in, threads), Network::SIZE, Network::SIZE, w, h, 1);

    // Guided filter (He et al. 2010): in every small window the result is a linear function of the brightness.
    const int radius = std::max(3, (int)std::lround((float)std::max(w, h) / 105));
    auto times = [&](const std::vector<float>& a, const std::vector<float>& b) { std::vector<float> c(n); for (size_t i = 0; i < n; i++) c[i] = a[i] * b[i]; return c; };
    const std::vector<float> g = mean(guide, w, h, radius), p = mean(r.rough, w, h, radius);
    const std::vector<float> gg = mean(times(guide, guide), w, h, radius), gp = mean(times(guide, r.rough), w, h, radius);
    std::vector<float> slope(n), base(n);
    for (size_t i = 0; i < n; i++) { slope[i] = (gp[i] - g[i] * p[i]) / (gg[i] - g[i] * g[i] + 4e-4f); base[i] = p[i] - slope[i] * g[i]; }
    slope = mean(slope, w, h, radius); base = mean(base, w, h, radius);
    r.fine.resize(n);
    for (size_t i = 0; i < n; i++) r.fine[i] = slope[i] * guide[i] + base[i];
    return r;
}

Subject ObjectFinder::subject(const uint32_t* argb, int w, int h) const {
    const Belief b = look(argb, w, h, (int)workerCount());
    Subject s{std::vector<uint8_t>(b.fine.size()), w, h};
    for (size_t i = 0; i < b.fine.size(); i++) s.d[i] = b.fine[i] > .5f;
    return s;
}

std::vector<Piece> ObjectFinder::find(const uint32_t* argb, int w, int h) const {
    std::vector<Piece> r;
    if (w < 32 || h < 32) return r;
    const Belief b = look(argb, w, h, 1);
    const size_t n = (size_t)w * h;
    const float k = (float)std::max(w, h) / SIDE;
    const int inner = std::max(2, (int)std::lround(6 * k));
    std::vector<uint8_t> seen(n);
    for (size_t first = 0; first < n; first++) {
        if (seen[first] || b.fine[first] <= .5f) continue;
        std::vector<uint8_t> object(n);
        float area = (float)fill({first}, w, n, object, [&](size_t p) { return b.fine[p] > .5f; });
        for (size_t p = first; p < n; p++) seen[p] |= object[p];
        if (area < .0133f * (float)n) continue;
        // Small holes are mistakes.
        std::vector<uint8_t> around(n);
        std::vector<size_t> border;
        for (size_t p = 0; p < n; p++) if (!object[p] && (p < (size_t)w || p + w >= n || p % w == 0 || (int)(p % w) == w - 1)) border.push_back(p);
        const float filled = (float)(n - fill(border, w, n, around, [&](size_t p) { return !object[p]; }));
        if (filled < 1.02f * area) { for (size_t p = 0; p < n; p++) object[p] = !around[p]; area = filled; }

        std::vector<uint8_t> rest(n);
        for (size_t p = 0; p < n; p++) rest[p] = !object[p];
        const std::vector<uint8_t> in = distance(rest, w), out = distance(object, w);
        float core = 0, sure = 0, rim = 0, edge = 0, unsure = 0;
        for (size_t p = 0; p < n; p++) {
            if (in[p] > inner) { core++; sure += b.rough[p]; }
            rim += in[p] == 1;
            unsure += b.rough[p] > .25f && b.rough[p] < .75f && out[p] <= 2 * inner;
            if (object[p]) edge += (float)((p < (size_t)w) + (p + w >= n) + (p % w == 0) + ((int)(p % w) == w - 1));
        }
        const bool complete = edge < .04f * (rim + edge), compact = core > .35f * area, clear = sure > .88f * core && unsure < 9 * k * (rim + edge);
        if (!complete || !compact || !clear) continue;
        // A little smaller, as the outermost pixels show some of the background, too.
        std::vector<Pt> o = traceRegion(w, h, [&](size_t p) { return object[p] != 0; }, -.5f * k, .6f * k);
        for (Pt& v : o) v = {v.x / (float)w, v.y / (float)h};
        r.push_back({std::move(o), 1});
    }
    return r;
}

}  // namespace mosaic
