// Runs a small convolutional neural network without any library.
#pragma once
#include "engine.h"

namespace mosaic {

class Network {
public:
    // Half precision needs half the time and memory. It is exact enough: compared to single precision, about 0.2 % of
    // the pixels end up on the other side of one half.
#if defined(__ARM_FEATURE_FP16_VECTOR_ARITHMETIC) || defined(NETWORK_HALF)
    typedef _Float16 real;
#else
    typedef float real;
#endif
    typedef real vec __attribute__((vector_size(8 * sizeof(real))));

    // Input and output are pictures of this size.
    static constexpr int SIZE = 320;

    // tools/network.py writes the model and describes its format. The data is only read here.
    Network(const uint8_t* model, size_t bytes);
    bool ok() const { return !steps_.empty(); }
    // Takes three values per pixel, one after the other, and returns one. Safe to call from several threads. Each of
    // them needs about 60 MB, which are kept for the next call until rest() is called.
    std::vector<float> run(const std::vector<float>& in, int threads = 1) const;
    void rest() const { std::lock_guard<std::mutex> lock(mu_); spare_.clear(); }

private:
    enum Kind { FILTER, HALVE, ENLARGE, JOIN, ADD, SIGMOID };
    struct Step { int32_t kind, out, a, b, from, to, width, spread, relu, weights; };
    // Channels lie in groups of eight, so that a pixel of a group is one vector.
    struct Tensor { int channels = 0, side = 0; size_t at = 0; int groups() const { return (channels + 7) / 8; } size_t size() const { return (size_t)groups() * side * side; } };

    static vec* row(vec* memory, const Tensor& t, int group, int y) { return memory + t.at + ((size_t)group * t.side + y) * t.side; }
    static bool winograd(const Step& s) { return s.width == 3 && s.spread == 1; }
    void plan(int count);
    void prepare(size_t step, const std::vector<float>& weights);
    void filter(size_t step, vec* memory, int from, int to) const;
    void filterPlain(size_t step, vec* memory, int from, int to) const;
    void enlarge(size_t step, vec* memory) const;

    std::vector<Step> steps_;
    std::vector<Tensor> tensors_;
    std::vector<std::vector<vec>> weights_, bias_;  // per step
    size_t memory_ = 0;
    int end_ = 0;
    mutable std::mutex mu_;
    mutable std::vector<std::unique_ptr<vec[]>> spare_;
};

}  // namespace mosaic
