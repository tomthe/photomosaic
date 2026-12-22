// Small portable vector layer: GCC/Clang vector extensions, one AVX or two NEON registers per v8f.
#pragma once
#include <cstdint>
#include <cstring>
#if defined(__AVX2__)
#include <immintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace mosaic {

typedef float v8f __attribute__((vector_size(32)));
typedef int32_t v8i __attribute__((vector_size(32)));
typedef int8_t v8b __attribute__((vector_size(8)));
typedef float v4f __attribute__((vector_size(16)));

inline v8f load8(const float* p) { v8f v; std::memcpy(&v, p, sizeof v); return v; }
inline void store8(float* p, v8f v) { std::memcpy(p, &v, sizeof v); }
inline v8f splat8(float x) { return v8f{x, x, x, x, x, x, x, x}; }
#if defined(__ARM_NEON)
inline v8f max8(v8f a, v8f b) {
    float32x4x2_t x, y;
    std::memcpy(&x, &a, 32); std::memcpy(&y, &b, 32);
    x.val[0] = vmaxq_f32(x.val[0], y.val[0]); x.val[1] = vmaxq_f32(x.val[1], y.val[1]);
    std::memcpy(&a, &x, 32);
    return a;
}
inline v8f min8(v8f a, v8f b) {
    float32x4x2_t x, y;
    std::memcpy(&x, &a, 32); std::memcpy(&y, &b, 32);
    x.val[0] = vminq_f32(x.val[0], y.val[0]); x.val[1] = vminq_f32(x.val[1], y.val[1]);
    std::memcpy(&a, &x, 32);
    return a;
}
#else
inline v8f max8(v8f a, v8f b) { return a > b ? a : b; }
inline v8f min8(v8f a, v8f b) { return a < b ? a : b; }
#endif
inline v8f abs8(v8f a) { return (v8f)((v8i)a & 0x7fffffff); }
inline float sum8(v8f a) { return (a[0] + a[4]) + (a[1] + a[5]) + (a[2] + a[6]) + (a[3] + a[7]); }

// Bit i is set if a[i] <= limit.
inline unsigned atMost(v8f a, float limit) {
#if defined(__AVX2__)
    return (unsigned)_mm256_movemask_ps(_mm256_cmp_ps((__m256)a, _mm256_set1_ps(limit), _CMP_LE_OQ));
#elif defined(__ARM_NEON)
    float32x4_t lo, hi, l = vdupq_n_f32(limit);
    std::memcpy(&lo, &a, 16);
    std::memcpy(&hi, (const char*)&a + 16, 16);
    static const uint16_t bits[8] = {1, 2, 4, 8, 16, 32, 64, 128};
    uint16x8_t m = vcombine_u16(vmovn_u32(vcleq_f32(lo, l)), vmovn_u32(vcleq_f32(hi, l)));
    return vaddvq_u16(vandq_u16(m, vld1q_u16(bits)));
#else
    unsigned m = 0;
    for (int i = 0; i < 8; i++) m |= (unsigned)(a[i] <= limit) << i;
    return m;
#endif
}

// Sum of squared differences of 32 bytes; differences up to slack[i] are free.
inline int distance32(const int8_t* a, const int8_t* b, const uint8_t* slack = nullptr) {
#if defined(__AVX2__)
    __m256i x = _mm256_loadu_si256((const __m256i*)a), y = _mm256_loadu_si256((const __m256i*)b);
    __m256i d = _mm256_sub_epi8(_mm256_max_epi8(x, y), _mm256_min_epi8(x, y));
    if (slack) d = _mm256_subs_epu8(d, _mm256_loadu_si256((const __m256i*)slack));
    __m256i z = _mm256_setzero_si256(), lo = _mm256_unpacklo_epi8(d, z), hi = _mm256_unpackhi_epi8(d, z);
    __m256i s = _mm256_add_epi32(_mm256_madd_epi16(lo, lo), _mm256_madd_epi16(hi, hi));
    __m128i t = _mm_add_epi32(_mm256_castsi256_si128(s), _mm256_extracti128_si256(s, 1));
    t = _mm_add_epi32(t, _mm_shuffle_epi32(t, 0x4e));
    return _mm_cvtsi128_si32(_mm_add_epi32(t, _mm_shuffle_epi32(t, 0xb1)));
#elif defined(__ARM_FEATURE_DOTPROD)
    uint8x16_t d0 = vreinterpretq_u8_s8(vabdq_s8(vld1q_s8(a), vld1q_s8(b)));
    uint8x16_t d1 = vreinterpretq_u8_s8(vabdq_s8(vld1q_s8(a + 16), vld1q_s8(b + 16)));
    if (slack) { d0 = vqsubq_u8(d0, vld1q_u8(slack)); d1 = vqsubq_u8(d1, vld1q_u8(slack + 16)); }
    return (int)vaddvq_u32(vdotq_u32(vdotq_u32(vdupq_n_u32(0), d0, d0), d1, d1));
#else
    int s = 0;
    for (int i = 0; i < 32; i++) {
        int d = a[i] > b[i] ? a[i] - b[i] : b[i] - a[i], free = slack ? slack[i] : 0;
        d = d > free ? d - free : 0;
        s += d * d;
    }
    return s;
#endif
}

// The same without slack for one code a and eight codes b, which are interleaved in groups of four bytes.
inline v8f distances32(const int8_t* a, const int8_t* b) {
#if defined(__AVX2__)
    const __m256i z = _mm256_setzero_si256();
    __m256i s = z, t = z;
    for (int g = 0; g < 8; g++, a += 4, b += 32) {
        int32_t four;
        std::memcpy(&four, a, 4);
        __m256i x = _mm256_set1_epi32(four), y = _mm256_loadu_si256((const __m256i*)b);
        __m256i d = _mm256_sub_epi8(_mm256_max_epi8(x, y), _mm256_min_epi8(x, y));
        __m256i lo = _mm256_unpacklo_epi8(d, z), hi = _mm256_unpackhi_epi8(d, z);
        s = _mm256_add_epi32(s, _mm256_madd_epi16(lo, lo)); t = _mm256_add_epi32(t, _mm256_madd_epi16(hi, hi));
    }
    return (v8f)_mm256_cvtepi32_ps(_mm256_hadd_epi32(s, t));
#elif defined(__ARM_FEATURE_DOTPROD)
    uint32x4_t s = vdupq_n_u32(0), t = s;
    for (int g = 0; g < 8; g++, a += 4, b += 32) {
        int32_t four;
        std::memcpy(&four, a, 4);
        int8x16_t x = vreinterpretq_s8_s32(vdupq_n_s32(four));
        uint8x16_t d = vreinterpretq_u8_s8(vabdq_s8(x, vld1q_s8(b))), e = vreinterpretq_u8_s8(vabdq_s8(x, vld1q_s8(b + 16)));
        s = vdotq_u32(s, d, d); t = vdotq_u32(t, e, e);
    }
    const float32x4_t r[2] = {vcvtq_f32_u32(s), vcvtq_f32_u32(t)};
    v8f v;
    std::memcpy(&v, r, 32);
    return v;
#else
    v8i s{};
    for (int i = 0; i < 256; i++) { int d = b[i] - a[i / 32 * 4 + i % 4]; s[i / 4 % 8] += d * d; }
    return __builtin_convertvector(s, v8f);
#endif
}

// out[i] = table[index[i]], 64 bytes out of 96.
inline void lookup64(const int8_t* table, const uint8_t* index, int8_t* out) {
#if defined(__AVX2__)
    for (int i = 0; i < 64; i += 32) {
        __m256i at = _mm256_loadu_si256((const __m256i*)(index + i)), r = _mm256_setzero_si256();
        // Every sixteen bytes of the table supply what lies in them. A set highest bit of the position yields 0.
        for (int k = 0; k < 96; k += 16) {
            __m256i part = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)(table + k)));
            __m256i pos = _mm256_adds_epu8(_mm256_sub_epi8(at, _mm256_set1_epi8((char)k)), _mm256_set1_epi8(0x70));
            r = _mm256_or_si256(r, _mm256_shuffle_epi8(part, pos));
        }
        _mm256_storeu_si256((__m256i*)(out + i), r);
    }
#elif defined(__ARM_NEON)
    const int8x16x4_t low = vld1q_s8_x4(table);
    const int8x16x2_t high = vld1q_s8_x2(table + 64);
    for (int i = 0; i < 64; i += 16) {
        uint8x16_t at = vld1q_u8(index + i);
        vst1q_s8(out + i, vqtbx2q_s8(vqtbl4q_s8(low, at), high, vsubq_u8(at, vdupq_n_u8(64))));
    }
#else
    for (int i = 0; i < 64; i++) out[i] = table[index[i]];
#endif
}

}  // namespace mosaic
