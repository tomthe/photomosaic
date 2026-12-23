#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#include "engine.h"

namespace mosaic {

struct OwnedImage { std::vector<uint8_t> data; Image img; };

size_t mipBytes(int w, int h, int levels);
Image mipView(const uint8_t* base, int w, int h, int levels);
// Resizes ARGB pixels (area average) and builds the mip levels.
OwnedImage buildImage(const uint32_t* argb, int w, int h, int tw, int th, int levels);

// Averages a plane down to w x h pixels, of which cw x ch lie on the plane.
void shrink(const Image::Plane& p, float cw, float ch, int w, int h, std::vector<float>& out);

// Samples a grid over the parallelogram centred on (cx,cy) with edge vectors (ux,uy), (vx,vy).
// Luma uses nu x nv samples, chroma half as many in both directions.
void sampleGrid(const Image& im, float cx, float cy, float ux, float uy, float vx, float vy, int nu, int nv,
                float* y, float* cb, float* cr);

unsigned workerCount();

// Runs fn(begin, end, thread) over [0,n) in chunks. tick(fraction) runs on the calling thread only and
// returns false to stop early. Returns false if stopped.
bool parallelFor(int n, int chunk, const std::function<void(int, int, int)>& fn,
                 const std::function<bool(float)>& tick = nullptr);

}  // namespace mosaic
