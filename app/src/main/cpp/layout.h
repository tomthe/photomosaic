#pragma once
#include "imaging.h"

namespace mosaic {


struct AspectClasses {
    std::vector<float> aspects;
    explicit AspectClasses(const std::vector<float>& wanted);
    int of(float aspect) const;
};

struct Context {
    const PhotoStore& store;
    const Image& target;
    const Settings& s;
    const DescWeights& weights;
    const std::vector<int>& photos;
    // Reports progress inside the current stage; false = cancelled.
    std::function<bool(const char*, float)> progress;
};

// Importance (>= 1) of a target region around (x, y).
float importance(const Context& c, float x, float y);

// Descriptor of the target under a tile.
Desc describeTile(const Context& c, const Tile& t, float* energy = nullptr);

// All placements worth scanning for one photo and tile aspect ratio.
void enumeratePlacements(int w, int h, float aspect, float maxTilt, float zoomMax, bool dense,
                         std::vector<Xform>& out);
Desc describePhoto(const Context& c, const Image& im, const Xform& x, float aspect);
void clampPlacement(Xform& x, int w, int h, float aspect, float zoomMax);

// Colour distance outside the range that recolouring can bridge, plus structure distance.
struct ScanMetric {
    float rangeY, rangeC, wY, wC, acScale;
    ScanMetric(const Settings& s, const DescWeights& w);
    // a: target, b: photo
    float dc(const float* a, const float* b) const {
        float y = std::max(0.f, std::fabs(a[0] - b[0]) - rangeY);
        float u = std::max(0.f, std::fabs(a[1] - b[1]) - rangeC);
        float v = std::max(0.f, std::fabs(a[2] - b[2]) - rangeC);
        return b[3] + wY * y * y + wC * (u * u + v * v);
    }
    float full(const Desc& a, const Desc& b, float dcCost) const { return dcCost + acScale * acDistance(a.ac, b.ac); }
};

// Each layout covers the whole target; an empty result means cancelled.
std::vector<Tile> layoutGrid(const Context& c);
std::vector<Tile> layoutAdaptive(const Context& c);

}  // namespace mosaic
