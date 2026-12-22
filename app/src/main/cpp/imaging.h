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

// Samples an n x n grid over the parallelogram centred on (cx,cy) with edge vectors (ux,uy), (vx,vy).
// Luma uses n x n samples, chroma n/2 x n/2.
void sampleGrid(const Image& im, float cx, float cy, float ux, float uy, float vx, float vy, int n,
                float* y, float* cb, float* cr);

constexpr int AC = 64;  // 40 luma + 12 + 12 chroma coefficients
struct Desc {
    alignas(16) int8_t ac[AC];
    float dc[4];         // Y, Cb, Cr means; [3] a cost added regardless of the target
};
struct DescWeights { float w[AC]; float scale; };

DescWeights makeWeights(float lines);
// energy (optional) receives the luma AC energy the descriptor grid can represent.
void describe(const float* y, const float* cb, const float* cr, const DescWeights& w, Desc& out,
              float* energy = nullptr);
// Penalty for photo crops that show next to nothing.
float dullness(float lumaEnergy, float lively);
void mirrorDesc(const Desc& in, Desc& out);
constexpr int DESC_N = 16;

inline int acDistance(const int8_t* a, const int8_t* b);

unsigned workerCount();

// Runs fn(begin, end, thread) over [0,n) in chunks. tick(fraction) runs on the calling thread only and
// returns false to stop early. Returns false if stopped.
bool parallelFor(int n, int chunk, const std::function<void(int, int, int)>& fn,
                 const std::function<bool(float)>& tick = nullptr);

}  // namespace mosaic

#if defined(__ARM_FEATURE_DOTPROD)
#include <arm_neon.h>
inline int mosaic::acDistance(const int8_t* a, const int8_t* b) {
    uint32x4_t acc = vdupq_n_u32(0);
    for (int i = 0; i < AC; i += 16) {
        uint8x16_t d = vreinterpretq_u8_s8(vabdq_s8(vld1q_s8(a + i), vld1q_s8(b + i)));
        acc = vdotq_u32(acc, d, d);
    }
    return (int)vaddvq_u32(acc);
}
#else
inline int mosaic::acDistance(const int8_t* a, const int8_t* b) {
    int s = 0;
    for (int i = 0; i < AC; i++) { int d = a[i] - b[i]; s += d * d; }
    return s;
}
#endif
