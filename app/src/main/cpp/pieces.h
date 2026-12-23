// Pieces of photos with an outline of their own: areas between contrast lines, and things that stand out.
#pragma once
#include "imaging.h"

namespace mosaic {

// In which direction a shape with these second moments is longest, and how much longer than wide it is.
void direction(float xx, float yy, float xy, float& axis, float& stretch);

struct Piece {
    std::vector<Pt> outline;  // fractions of the photo's width and height
    float quality = 0;        // 0 to 1
};

// The areas of a photo, found in its small version in the index.
std::vector<Piece> findAreas(const Image& photo);

// A piece is described by the cells of a square window around its centre. The window is WINDOW times as wide as the
// root of the piece's area.
constexpr float WINDOW = 2.6f;
constexpr int CELLS = 16;

// What the search has to know about a piece. Lengths are pixels of the photo in the index. Part of the file format.
struct PieceInfo {
    uint8_t cells[CELLS * CELLS / 8];  // which ones it covers, one bit each
    float x, y, side;                  // centre and size of the window
    uint8_t mean[3];                   // luma, cb, cr
    uint8_t spread;                    // standard deviation of the luma
    uint8_t axis;                      // direction in which it is longest, 256 = half a turn
    uint8_t stretch;                   // how much longer than wide it is, 32 = not at all
    uint8_t quality;
    uint8_t points;                    // of the outline
};
static_assert(sizeof(PieceInfo) == 52);

// The pieces of a photo as the store keeps them: the infos, then the outlines as pairs of fractions of 65535.
struct PackedPieces { int count = 0; std::vector<uint8_t> data; };
PackedPieces packPieces(const Image& photo, const std::vector<Piece>& pieces);

}  // namespace mosaic
