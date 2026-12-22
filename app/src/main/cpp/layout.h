#pragma once
#include <memory>
#include "placements.h"

namespace mosaic {

struct AspectClasses {
    std::vector<float> aspects;
    explicit AspectClasses(const std::vector<float>& wanted);
    int of(float aspect) const;
};

struct Context {
    const Snapshot& store;
    const Image& target;
    const Settings& s;
    const Coder& coder;
    const std::vector<int>& photos;
    // Reports progress inside the current stage; false = cancelled.
    std::function<bool(const char*, float)> progress;
};

// Importance (>= 1) of a target region around (x, y).
float importance(const Context& c, float x, float y);

// Descriptor of the target under a tile.
Desc describeTile(const Context& c, const Tile& t);

// Each layout covers the whole target. The styles plan up to n different ones, none if cancelled.
using Layouts = std::vector<std::vector<Tile>>;
std::vector<Tile> layoutGrid(const Context& c);
Layouts layoutAdaptive(const Context& c, int n);
Layouts layoutPolygons(const Context& c, int n);
Layouts layoutCollage(const Context& c, int n);

// Plans n layouts at once. Plan gets the number of the layout and a function to call with the fraction it has done.
// When that returns false, the plan is no longer needed. From is the progress already made in this stage.
using Tick = std::function<bool(float)>;
Layouts planAtOnce(const Context& c, int n, float from, const std::function<std::vector<Tile>(int, const Tick&)>& plan);

// Whether a point of the tile, given as fractions -0.5 to 0.5 of its sides, ends up on the finished picture.
bool tileVisible(const Tile& t, float u, float v, float targetW, float targetH);

// Small version of the target used to plan irregular layouts. It only shows the outlines of larger shapes, no
// texture. Coordinates are field pixels of k target pixels.
struct Field {
    int w, h;
    float cw, ch, k;             // exact canvas size; the last row and column may stick out
    std::vector<float> c[3];     // luma and weighted chroma, centred on 0
    std::vector<float> area;     // wanted tile area
    // The more contrast, the closer borders follow the outlines, and the less regular tiles become.
    Field(const Context& c, int pixels, float contrast);
    int at(float x, float y) const {
        return std::clamp((int)y, 0, h - 1) * w + std::clamp((int)x, 0, w - 1);
    }
};

// Partition of the canvas into convex cells, one per tile, that already keep to regions of similar colour.
// Corners are shared: cells list indices into v, ordered so that the shoelace area is positive.
struct Cells {
    struct Corner { double x, y; int walls; };  // walls: 1 on a vertical, 2 on a horizontal canvas border
    std::vector<Corner> v;
    std::vector<std::vector<int>> cells;
    std::vector<float> area;  // wanted
};
// Different variants start from different positions.
Cells planCells(const Field& f, int count, int variant);

}  // namespace mosaic
