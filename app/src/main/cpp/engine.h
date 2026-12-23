// Photo mosaic matching engine. Platform independent: used by the app through JNI and by tools/mosaic_cli.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mosaic {

enum Style { STYLE_ADAPTIVE = 0, STYLE_GRID = 1, STYLE_POLYGONS = 2, STYLE_COLLAGE = 3, STYLE_SEGMENTS = 4, STYLE_OBJECTS = 5 };

struct Settings {
    int tiles = 150;        // wanted number of tiles
    float recolor = 0.35f;  // 0..1, how far a photo may be shifted towards the target colours
    float lines = 0.5f;     // 0..1, colour accuracy versus alignment of contrast lines
    float maxTilt = 10.f;   // degrees
    float variation = 0.5f; // 0..1, spread of tile sizes
    bool mirror = true;
    int maxUses = 1;        // how often one photo (or a near-duplicate of it) may appear
    float zoom = 2.5f;      // how far a photo may be cropped beyond the minimum
    int style = STYLE_ADAPTIVE;
    float lively = 0.5f;    // 0..1, preference for photos with visible content over plain surfaces
    float whole = 0.4f;     // 0..1, preference for showing as much as possible of each photo
    int64_t own = 0;        // the photo that the target shows: neither it nor its near-duplicates are used
    // Areas that matter more, e.g. faces: x, y, radius as fractions of the target width.
    struct Focus { float x, y, r; };
    std::vector<Focus> focus;

    // What recolouring may do: shift in brightness and colour (levels), additional slope from the centre to
    // the edges, change of contrast.
    float rangeY() const { return 60 * recolor; }
    float rangeC() const { return 36 * recolor; }
    float slopeY() const { return rangeY(); }
    float slopeC() const { return rangeC(); }
    float gainLo() const { return 1 - .45f * recolor; }
    float gainHi() const { return 1 + .8f * recolor; }
    // Weights of differences in colour and in the contrast lines.
    float colourWeight() const { return 1 - .6f * lines; }
    float lineWeight() const { return lines * (1 + lines); }
};

struct Pt { float x, y; };

// Image with mip levels, luma at full and chroma at half resolution.
struct Image {
    static constexpr int MAX_LEVELS = 6;
    int w = 0, h = 0, levels = 0;
    struct Plane { const uint8_t* d; int w, h; };
    Plane y[MAX_LEVELS], cb[MAX_LEVELS], cr[MAX_LEVELS];
};

// Rotated rectangle on the target. Coordinates are target pixels.
struct Tile {
    float cx, cy, w, h;
    float angle = 0;       // radians
    std::vector<Pt> poly;  // optional visible outline in target pixels; empty = the whole rectangle
    int z = 0;             // drawing order
    // Optional MASK_N x MASK_N samples of the rectangle, 0 = hidden below other tiles. Only guides matching.
    static constexpr int MASK_N = 24;
    std::vector<uint8_t> mask{};
};

// Placement of a photo in a tile: photo = c + s * R(theta) * M * tile, where the tile is scaled to
// area 1, s and c are thumbnail pixels and M mirrors x.
struct Xform { float cx, cy, s, theta; bool mirror; };

// New luma = gain * (luma - meanY) + meanY + shift[0], chroma gets shift[1] and shift[2]. slopeX and slopeY
// are added on top, multiplied by the position in the tile from -1 to 1.
struct Recolor { float gain, meanY, shift[3], slopeX[3], slopeY[3]; };

struct Candidate {
    int photo;  // index into the snapshot
    Xform xf;
    Recolor rc;
    float cost;
    std::shared_ptr<const std::vector<Pt>> cut{};  // outline in fractions of the photo, if only a piece of it is shown
};

struct TileResult {
    Tile tile;
    std::vector<Candidate> cands;  // [0] is the chosen one, the rest are ordered by cost
};

struct Result {
    int w = 0, h = 0;
    std::vector<TileResult> tiles;
    // The target in a few pixels, for what tiny gaps between pieces show. Empty if there are none.
    std::vector<uint32_t> ground;
    int groundW = 0, groundH = 0;
    std::string error;
};

// Return false to cancel. Always called on the thread that called generate().
using Progress = std::function<bool(const char* stage, float fraction)>;

// The records of a store at one moment. Stays valid whatever happens to the store afterwards.
class Snapshot {
public:
    // tw and th are the size of the small picture, or the number of pieces and 0. All are 0 if there is nothing to show.
    struct Photo { int64_t id, mtime; uint64_t offset; uint32_t bytes; int tw, th; };
    Snapshot() = default;
    Snapshot(const Snapshot&) = delete;
    ~Snapshot();
    const std::vector<Photo>& photos() const { return photos_; }
    const uint8_t* data(int index) const;  // nullptr if there is none
    Image image(int index) const;          // w == 0 if the photo couldn't be decoded
    int find(int64_t id) const { auto it = byId_.find(id); return it == byId_.end() ? -1 : it->second; }

private:
    friend class PhotoStore;
    std::vector<Photo> photos_;
    std::unordered_map<int64_t, int> byId_;
    uint8_t* base_ = nullptr;
    uint64_t mapped_ = 0;
};

struct PackedPieces;

// Append-only file with one record per photo: a small picture in several resolutions, or the pieces that can be cut
// out of the photo. Safe to use from several threads.
class PhotoStore {
public:
    static constexpr int THUMB = 128;
    enum Kind { PICTURES, PIECES };

    explicit PhotoStore(const std::string& path, Kind kind = PICTURES);
    ~PhotoStore();
    bool ok() const { return fd_ >= 0; }
    // Pixels are 0xAARRGGBB. w == 0 records a photo that can't be decoded so that it isn't retried.
    bool add(int64_t id, int64_t mtime, const uint32_t* argb, int w, int h);
    bool add(int64_t id, int64_t mtime, const PackedPieces& pieces);
    void retain(const std::unordered_set<int64_t>& ids);
    std::shared_ptr<const Snapshot> snapshot();

private:
    struct Header { uint32_t magic, bytes; int64_t id, mtime; int32_t tw, th; };
    bool valid(const Header& h) const;
    bool append(Header h, const std::vector<uint8_t>& data);
    void load();
    std::string path_;
    Kind kind_;
    int fd_ = -1;
    uint64_t size_ = 0;
    std::vector<Snapshot::Photo> photos_;
    std::unordered_map<int64_t, int> byId_;
    std::shared_ptr<const Snapshot> current_;  // empty after changes
    std::mutex mu_;
};

// Finds the areas of photos that are new or were changed in the store of pictures, in the given order. Returns false
// if progress stopped it.
bool updateAreas(const Snapshot& pictures, PhotoStore& areas, const std::vector<int64_t>& ids, const Progress& progress);

// Marks the main thing in a picture with 1.
struct Subject { std::vector<uint8_t> d; int w = 0, h = 0; };

// allowed == nullptr uses every photo. pieces has to be there for the styles that are made of them, subject is optional.
Result generate(const Snapshot& store, const uint32_t* target, int w, int h, const Settings& s,
                const std::unordered_set<int64_t>* allowed, const Progress& progress, const Snapshot* pieces = nullptr,
                const Subject* subject = nullptr);

std::string toJson(const Result& r, const Snapshot& store);

}  // namespace mosaic
