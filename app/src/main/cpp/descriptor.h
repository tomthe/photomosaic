// Fingerprints of image regions: mean colour, brightness slope and the low DCT frequencies, which hold the
// position, direction and strength of contrast lines.
#pragma once
#include "imaging.h"
#include "simd.h"

namespace mosaic {

constexpr int AC = 64, HALF = AC / 2;
constexpr float CHROMA = 1.5f;  // weight of colour relative to brightness

// 32 luma coefficients in order of frequency, then 8 more luma and 2 x 12 chroma ones.
struct alignas(32) Code { int8_t ac[AC]; };

struct Desc {
    Code code;
    float y, cb, cr;  // means
    float sx, sy;     // lowest horizontal and vertical luma coefficient, not part of the code
    float energy;     // luma variance expressed by the coefficients
    float power;      // squared length of the first half of the code
};

// Weighting and quantisation of the coefficients.
struct Coder {
    alignas(32) float weight[96];     // of 8 x 8 luma, 4 x 4 cb and 4 x 4 cr frequencies; 0 if not part of the code
    alignas(32) float shown[64];      // 1 for the luma coefficients that count for the energy, else 0
    float slope;                      // squared weight of sx and sy
    alignas(32) uint8_t slack[HALF];  // differences in the second half that recolouring can bridge
    float perUnit;                    // squared code units to squared brightness levels

    // slackC: chroma slope, in levels between centre and edge, that recolouring can add
    Coder(float colourWeight, float lineWeight, float slackC);
    // Rows are vertical, lanes horizontal frequencies.
    void encode(const v8f (&y)[8], const v4f (&cb)[4], const v4f (&cr)[4], Desc& d) const;
    static Code mirrored(const Code& c);
};
// First DCT coefficient of a ramp from -1 to 1.
constexpr float RAMP = .573f;

// Float pixels with half-size chroma. All regions described from it start and end on even pixels.
struct Raster {
    int w = 0, h = 0;  // even
    std::vector<float> y, cb, cr;
    void resize(int width, int height);
};

// Describes regions that share their horizontal extent: the rows are projected once, then each region
// only needs a short vertical pass.
class Projector {
public:
    static constexpr int MAX_SIDE = 192;  // longest region, in pixels
    // Projects the pixel rows [y0, y1) of the columns [x0, x0 + w).
    void rows(const Raster& r, int x0, int w, int y0, int y1);
    // A region of h rows starting at y (absolute, inside the projected rows).
    void describe(int y, int h, const Coder& c, Desc& d) const;

private:
    int first_ = 0;
    std::vector<v8f> luma_;
    std::vector<v4f> cb_, cr_;
};

// Penalty for photo crops that show next to nothing.
inline float dullness(float energy, float lively) { return lively * 260 * std::exp(-energy / 150); }

}  // namespace mosaic
