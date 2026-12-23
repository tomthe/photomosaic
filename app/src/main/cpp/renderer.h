// Draws tiles from photos.
#pragma once
#include "imaging.h"

namespace mosaic {

// A photo in its tile. Lengths are fractions of the mosaic's width. x and y are the photo's point at the centre
// of the tile, as fractions of its width and height; s is the width of its crop as a fraction of its width.
struct Placed {
    float cx, cy, w, h, angle;
    float x, y, s, theta;
    bool mirror;
    Recolor rc;
    std::vector<Pt> poly;  // empty = the whole rectangle
    std::vector<Pt> clip;  // hides everything outside, unless it is empty
};
Placed place(const Result& r, const Tile& t, const Candidate& c, const Snapshot& store);

// 0xAARRGGBB, no gaps between the rows.
struct Pixels { const uint32_t* d; int w, h; };

// Part of a mosaic: its first pixel is at (left, top) of a mosaic that is scale pixels wide. Starts out as zeros,
// colours are premultiplied with alpha.
struct Canvas { uint32_t* d; int left, top, w, h; float scale; };

// Adds a tile to the canvas; without a photo it is grey. Tiles that lie side by side add up without seams. With
// overlap the tile covers what is below it and casts a shadow.
void drawTile(const Canvas& c, const Placed& t, const Pixels* photo, bool overlap);
void drawTile(const Canvas& c, const Placed& t, const Image& thumb, bool overlap);

}  // namespace mosaic
