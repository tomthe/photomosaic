// Splits pictures into a tree of segments: areas of one colour, joined pairwise into larger and larger ones.
#pragma once
#include "imaging.h"

namespace mosaic {

// Brightness and colour in equal resolution. Differences in colour count more, as everywhere in the engine.
struct Planes {
    int w = 0, h = 0;
    std::vector<float> c[3];
    Planes() = default;
    Planes(int width, int height);
    explicit Planes(const Image& im);
};

struct SegmentTree {
    struct Node {
        int left = -1, right = -1, parent = -1;
        int from = 0, to = 0;            // ranks of the superpixels it consists of
        int part = 0;
        float area = 0, x = 0, y = 0;    // in pixels, x and y are its centre
        float xx = 0, yy = 0, xy = 0;    // second moments around the centre
        float c[3] = {};                 // mean colour
        float outline = 0;               // length without the edge of the picture
        float contrast = 0;              // along the outline, on average
        float inside = 0;                // between neighbouring superpixels inside, on average
        float split = 0;                 // between its two halves
    };
    int w = 0, h = 0;
    std::vector<int> rank;    // of the superpixel at each pixel
    std::vector<Node> nodes;  // halves come before the whole
    bool contains(int node, size_t pixel) const { return rank[pixel] >= nodes[node].from && rank[pixel] < nodes[node].to; }
    // Works out area, centre, moments and mean colour of all nodes.
    void measure(const Planes& p);
};

// Segments never grow beyond the given share of the picture, nor across the border between two parts.
SegmentTree segmentTree(const Planes& p, int superpixels, float largest = 1, const uint8_t* part = nullptr);

// Zones have no strong contrast line inside, but are surrounded by such lines. Returns the zone of every superpixel.
// Superpixels at the border between two zones swap pixels until the border is smooth and follows the line exactly.
std::vector<int> findZones(SegmentTree& t, const Planes& p, float strong, float smallest);

// Outline of the connected area around a pixel at its upper edge. Corners are at whole numbers, the area is on the
// right side in the direction of the points.
std::vector<Pt> traceOutline(int w, int h, int x, int y, const std::function<bool(size_t)>& inside);
// All outlines of an area, around it and around its holes, as one polygon: lines that lead from one to the next and
// back again cancel out. The area grows by the margin.
std::vector<Pt> traceRegion(int w, int h, const std::function<bool(size_t)>& inside, float margin, float tolerance);
// Rounds off its steps between the pixels.
std::vector<Pt> smoothOutline(const std::vector<Pt>& steps, int rounds = 2);
// Leaves out points that change the shape by less than the tolerance (Douglas-Peucker).
std::vector<Pt> simplifyOutline(const std::vector<Pt>& p, float tolerance);

}  // namespace mosaic
