#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pieces.h"

namespace mosaic {

namespace {
constexpr uint32_t MAGIC[] = {0x314D5450, 0x31435450};  // bump when the layout of the records changes
constexpr int LEVELS = 3;

bool writeAll(int fd, const void* data, size_t n, uint64_t off) {
    auto* p = (const uint8_t*)data;
    while (n) {
        ssize_t k = pwrite(fd, p, n, (off_t)off);
        if (k <= 0) return false;
        p += k; off += k; n -= k;
    }
    return true;
}
}  // namespace

PhotoStore::PhotoStore(const std::string& path, Kind kind) : path_(path), kind_(kind) {
    fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ >= 0) load();
}

PhotoStore::~PhotoStore() { if (fd_ >= 0) close(fd_); }

bool PhotoStore::valid(const Header& h) const {
    if (h.magic != MAGIC[kind_] || h.tw < 0 || h.th < 0) return false;
    if (kind_ == PIECES) return h.bytes >= h.tw * sizeof(PieceInfo) && h.bytes < (1u << 24);
    return h.tw <= THUMB && h.th <= THUMB && h.bytes == (h.tw ? mipBytes(h.tw, h.th, LEVELS) : 0);
}

void PhotoStore::load() {
    photos_.clear(); byId_.clear(); current_.reset();
    struct stat st {};
    fstat(fd_, &st);
    uint64_t off = 0, total = st.st_size;
    Header h;
    while (off + sizeof h <= total && pread(fd_, &h, sizeof h, (off_t)off) == (ssize_t)sizeof h) {
        if (!valid(h) || off + sizeof h + h.bytes > total) break;
        Snapshot::Photo p{h.id, h.mtime, off + sizeof h, h.bytes, h.tw, h.th};
        auto it = byId_.find(h.id);
        if (it != byId_.end()) photos_[it->second] = p;
        else { byId_[h.id] = (int)photos_.size(); photos_.push_back(p); }
        off += sizeof h + h.bytes;
    }
    size_ = off;  // a partly written tail is overwritten by the next add()
    if (off < total && ftruncate(fd_, (off_t)off) != 0) { close(fd_); fd_ = -1; }
}

bool PhotoStore::append(Header h, const std::vector<uint8_t>& data) {
    h.magic = MAGIC[kind_]; h.bytes = (uint32_t)data.size();
    std::vector<uint8_t> rec(sizeof h + data.size());
    std::memcpy(rec.data(), &h, sizeof h);
    if (!data.empty()) std::memcpy(rec.data() + sizeof h, data.data(), data.size());
    std::lock_guard<std::mutex> g(mu_);
    if (fd_ < 0 || !writeAll(fd_, rec.data(), rec.size(), size_)) return false;
    Snapshot::Photo p{h.id, h.mtime, size_ + sizeof h, h.bytes, h.tw, h.th};
    size_ += rec.size();
    current_.reset();
    auto it = byId_.find(h.id);
    if (it != byId_.end()) photos_[it->second] = p;
    else { byId_[h.id] = (int)photos_.size(); photos_.push_back(p); }
    return true;
}

bool PhotoStore::add(int64_t id, int64_t mtime, const uint32_t* argb, int w, int h) {
    Header hd{0, 0, id, mtime, 0, 0};
    if (w <= 0 || h <= 0) return append(hd, {});
    float k = (float)THUMB / std::max(w, h);
    // very long panoramas keep a usable short side
    hd.tw = std::clamp((int)std::lrint(w * k), 16, THUMB);
    hd.th = std::clamp((int)std::lrint(h * k), 16, THUMB);
    return append(hd, buildImage(argb, w, h, hd.tw, hd.th, LEVELS).data);
}

bool PhotoStore::add(int64_t id, int64_t mtime, const PackedPieces& pieces) {
    return append({0, 0, id, mtime, pieces.count, 0}, pieces.data);
}

void PhotoStore::retain(const std::unordered_set<int64_t>& ids) {
    std::lock_guard<std::mutex> g(mu_);
    if (fd_ < 0) return;
    std::vector<Snapshot::Photo> kept;
    uint64_t live = 0;
    for (auto& p : photos_) {
        if (!ids.count(p.id)) continue;
        kept.push_back(p);
        live += sizeof(Header) + p.bytes;
    }
    if (live * 5 > size_ * 4) {
        // Not worth rewriting the file: what is gone is only forgotten until it is loaded again.
        if (kept.size() == photos_.size()) return;
        photos_.swap(kept); byId_.clear(); current_.reset();
        for (size_t i = 0; i < photos_.size(); i++) byId_[photos_[i].id] = (int)i;
        return;
    }
    std::string tmp = path_ + ".tmp";
    int out = open(tmp.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (out < 0) return;
    uint64_t off = 0;
    bool good = true;
    std::vector<uint8_t> buf;
    for (auto& p : kept) {
        buf.resize(sizeof(Header) + p.bytes);
        good = pread(fd_, buf.data(), buf.size(), (off_t)(p.offset - sizeof(Header))) == (ssize_t)buf.size() &&
               writeAll(out, buf.data(), buf.size(), off);
        if (!good) break;
        off += buf.size();
    }
    if (!good || fsync(out) != 0 || rename(tmp.c_str(), path_.c_str()) != 0) {
        close(out); unlink(tmp.c_str());
        return;
    }
    close(fd_); fd_ = out;
    load();
}

std::shared_ptr<const Snapshot> PhotoStore::snapshot() {
    std::lock_guard<std::mutex> g(mu_);
    if (!current_) {
        auto s = std::make_shared<Snapshot>();
        s->photos_ = photos_; s->byId_ = byId_;
        void* p = size_ && fd_ >= 0 ? mmap(nullptr, size_, PROT_READ, MAP_SHARED, fd_, 0) : MAP_FAILED;
        if (p != MAP_FAILED) {
            s->base_ = (uint8_t*)p; s->mapped_ = size_;
            madvise(p, size_, MADV_WILLNEED);
        }
        current_ = s;
    }
    return current_;
}

Snapshot::~Snapshot() { if (base_) munmap(base_, mapped_); }

const uint8_t* Snapshot::data(int i) const {
    const Photo& p = photos_[i];
    return p.bytes && base_ && p.offset + p.bytes <= mapped_ ? base_ + p.offset : nullptr;
}

Image Snapshot::image(int i) const {
    const uint8_t* d = data(i);
    return d ? mipView(d, photos_[i].tw, photos_[i].th, LEVELS) : Image{};
}

}  // namespace mosaic
