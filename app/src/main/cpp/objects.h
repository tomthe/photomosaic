// Finds the things that photos show, such as people, animals or cups, so that they can be cut out.
#pragma once
#include "network.h"
#include "pieces.h"

namespace mosaic {

class ObjectFinder {
public:
    static constexpr int SIDE = 640;  // a good size for the longer side of a photo

    ObjectFinder(const uint8_t* model, size_t bytes) : net_(model, bytes) {}
    bool ok() const { return net_.ok(); }
    // The things in a photo that are complete, large and clear enough. Safe to call from several threads.
    std::vector<Piece> find(const uint32_t* argb, int w, int h) const;
    // Where the main thing is, whether it could be cut out or not.
    Subject subject(const uint32_t* argb, int w, int h) const;
    // Frees memory that is kept for the next call.
    void rest() const { net_.rest(); }

private:
    // How much every pixel belongs to the main thing from 0 to 1: what the network says, and the same along the edges
    // in the photo.
    struct Belief { std::vector<float> rough, fine; };
    Belief look(const uint32_t* argb, int w, int h, int threads) const;

    Network net_;
};

}  // namespace mosaic
