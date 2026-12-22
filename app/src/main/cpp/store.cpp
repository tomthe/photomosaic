#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "imaging.h"

namespace mosaic {

namespace {
constexpr uint32_t MAGIC = 0x314D5450;  // bump when the record layout changes
constexpr int LEVELS = 3;
struct Header { uint32_t magic; uint32_t bytes; int64_t id, mtime; int32_t tw, th; };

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

PhotoStore::PhotoStore(const std::string& path) : path_(path) {
    fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ >= 0) load();
}

PhotoStore::~PhotoStore() { if (fd_ >= 0) close(fd_); }

void PhotoStore::load() {
    photos_.clear(); byId_.clear(); current_.reset();
    struct stat st {};
    fstat(fd_, &st);
    uint64_t off = 0, total = st.st_size;
    Header h;
    while (off + sizeof h <= total && pread(fd_, &h, sizeof h, (off_t)off) == (ssize_t)sizeof h) {
        bool valid = h.magic == MAGIC && h.tw >= 0 && h.tw <= THUMB && h.th >= 0 && h.th <= THUMB &&
                     h.bytes == (h.tw ? mipBytes(h.tw, h.th, LEVELS) : 0) && off + sizeof h + h.bytes <= total;
        if (!valid) break;
        Snapshot::Photo p{h.id, h.mtime, off + sizeof h, h.tw, h.th};
        auto it = byId_.find(h.id);
        if (it != byId_.end()) photos_[it->second] = p;
        else { byId_[h.id] = (int)photos_.size(); photos_.push_back(p); }
        off += sizeof h + h.bytes;
    }
    size_ = off;  // a partly written tail is overwritten by the next add()
    if (off < total && ftruncate(fd_, (off_t)off) != 0) { close(fd_); fd_ = -1; }
}

bool PhotoStore::add(int64_t id, int64_t mtime, const uint32_t* argb, int w, int h) {
    Header hd{MAGIC, 0, id, mtime, 0, 0};
    std::vector<uint8_t> rec(sizeof hd);
    if (w > 0 && h > 0) {
        float k = (float)THUMB / std::max(w, h);
        // very long panoramas keep a usable short side
        hd.tw = std::clamp((int)std::lrint(w * k), 16, THUMB);
        hd.th = std::clamp((int)std::lrint(h * k), 16, THUMB);
        OwnedImage o = buildImage(argb, w, h, hd.tw, hd.th, LEVELS);
        hd.bytes = (uint32_t)o.data.size();
        rec.insert(rec.end(), o.data.begin(), o.data.end());
    }
    std::memcpy(rec.data(), &hd, sizeof hd);
    std::lock_guard<std::mutex> g(mu_);
    if (fd_ < 0 || !writeAll(fd_, rec.data(), rec.size(), size_)) return false;
    Snapshot::Photo p{id, mtime, size_ + sizeof hd, hd.tw, hd.th};
    size_ += rec.size();
    current_.reset();
    auto it = byId_.find(id);
    if (it != byId_.end()) photos_[it->second] = p;
    else { byId_[id] = (int)photos_.size(); photos_.push_back(p); }
    return true;
}

void PhotoStore::retain(const std::unordered_set<int64_t>& ids) {
    std::lock_guard<std::mutex> g(mu_);
    if (fd_ < 0) return;
    std::vector<Snapshot::Photo> kept;
    uint64_t live = 0;
    for (auto& p : photos_) {
        if (!ids.count(p.id)) continue;
        kept.push_back(p);
        live += sizeof(Header) + (p.tw ? mipBytes(p.tw, p.th, LEVELS) : 0);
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
        buf.resize(sizeof(Header) + (p.tw ? mipBytes(p.tw, p.th, LEVELS) : 0));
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

Image Snapshot::image(int i) const {
    const Photo& p = photos_[i];
    if (!p.tw || !base_ || p.offset + mipBytes(p.tw, p.th, LEVELS) > mapped_) return {};
    return mipView(base_ + p.offset, p.tw, p.th, LEVELS);
}

}  // namespace mosaic
