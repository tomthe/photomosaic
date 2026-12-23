// Mosaics of pieces that keep the outline they have in their photo.
#pragma once
#include "layout.h"
#include "pieces.h"

namespace mosaic {

// Covers the target with pieces out of the store. group tells which photos count as the same one, subject may be
// nullptr. False if cancelled.
bool cutouts(const Context& c, const Snapshot& pieces, const std::vector<int>& group, const Subject* subject, Result& r);

}  // namespace mosaic
