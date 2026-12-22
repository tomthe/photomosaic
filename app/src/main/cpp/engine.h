// Photo mosaic matching engine. Platform independent: used by the app through JNI and by tools/mosaic_cli.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mosaic {

enum Style { STYLE_ADAPTIVE = 0, STYLE_GRID = 1, STYLE_POLYGONS = 2, STYLE_COLLAGE = 3 };

struct Settings {
    int tiles = 120;        // wanted number of tiles
    float recolor = 0.35f;  // 0..1, how far a photo may be shifted towards the target colours
    float lines = 0.5f;     // 0..1, colour accuracy versus alignment of contrast lines
    float maxTilt = 10.f;   // degrees
    float variation = 0.5f; // 0..1, spread of tile sizes
    bool mirror = true;
    int maxUses = 1;        // how often one photo (or a near-duplicate of it) may appear
    float zoom = 1.5f;      // how far a photo may be cropped beyond the minimum
    int style = STYLE_ADAPTIVE;
    float lively = 0.4f;    // 0..1, preference for photos with visible content over plain surfaces
    // Areas that matter more, e.g. faces: x, y, radius as fractions of the target width.
    struct Focus { float x, y, r; };
    std::vector<Focus> focus;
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

struct Recolor { float gain, meanY, dy, dcb, dcr; };

struct Candidate {
    int photo;  // index into the store
    Xform xf;
    Recolor rc;
    float cost;
};

struct TileResult {
    Tile tile;
    std::vector<Candidate> cands;  // [0] is the chosen one, the rest are ordered by cost
};

struct Result {
    int w = 0, h = 0;
    std::vector<TileResult> tiles;
    std::string error;
};

// Return false to cancel. Always called on the thread that called generate().
using Progress = std::function<bool(const char* stage, float fraction)>;

// Append-only file with one small multi-resolution thumbnail per photo.
class PhotoStore {
public:
    static constexpr int THUMB = 128;
    struct Photo { int64_t id, mtime; uint64_t offset; int tw, th; };

    explicit PhotoStore(const std::string& path);
    ~PhotoStore();
    bool ok() const { return fd_ >= 0; }
    // Pixels are 0xAARRGGBB. w == 0 records a photo that can't be decoded so that it isn't retried.
    bool add(int64_t id, int64_t mtime, const uint32_t* argb, int w, int h);
    std::vector<std::pair<int64_t, int64_t>> entries();
    void retain(const std::unordered_set<int64_t>& ids);

    // The view stays valid until the next retain().
    void map();
    const std::vector<Photo>& photos() const { return photos_; }
    Image image(int index) const;
    std::mutex& mutex() { return mu_; }

private:
    void load();
    void unmap();
    std::string path_;
    int fd_ = -1;
    uint64_t size_ = 0, mapped_ = 0;
    uint8_t* base_ = nullptr;
    std::vector<Photo> photos_;
    std::unordered_map<int64_t, int> byId_;
    std::mutex mu_;
};

// allowed == nullptr uses every photo.
Result generate(PhotoStore& store, const uint32_t* target, int w, int h, const Settings& s,
                const std::unordered_set<int64_t>* allowed, const Progress& progress);

std::string toJson(const Result& r, const PhotoStore& store);

}  // namespace mosaic
