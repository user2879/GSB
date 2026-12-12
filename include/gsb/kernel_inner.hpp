#pragma once

#include <cmath>
#include <cstdint>

#if defined(GSB_USE_AVX2)
#include <immintrin.h>
#endif

#include "gsb/types.hpp"

namespace gsb {
namespace inner {

constexpr int kTileWidth =
#if defined(GSB_USE_AVX2)
    8;
#else
    4;
#endif

// Read one X element as double regardless of its stored precision.
template <typename XV>
inline double xload(const XV& x, std::size_t idx) {
    return static_cast<double>(x[idx]);
}

// One CSR row against one contiguous tile of TW batch vectors.
// acc[0..TW) holds running dot products in a FIXED order: non-zeros are
// swept in CSR (column) order and every accumulator receives the same
// operation sequence, so results are bit-identical on every thread count.
// All accumulation happens in double precision.
template <int TW, typename Vals>
inline void row_tile(const Vals& vals, const uint32_t* cols, uint64_t p0,
                     uint64_t p1, const double* xbase, uint32_t K,
                     uint32_t klo, double acc[TW]) {
#if defined(GSB_USE_AVX2) && TW == 8
    __m256d a0 = _mm256_setzero_pd();
    __m256d a1 = _mm256_setzero_pd();
    for (uint64_t p = p0; p < p1; ++p) {
        const double w = static_cast<double>(vals[p]);
        const __m256d wv = _mm256_set1_pd(w);
        const double* xp = xbase + static_cast<std::size_t>(cols[p]) * K + klo;
        a0 = _mm256_fmadd_pd(wv, _mm256_loadu_pd(xp), a0);
        a1 = _mm256_fmadd_pd(wv, _mm256_loadu_pd(xp + 4), a1);
    }
    _mm256_storeu_pd(acc, a0);
    _mm256_storeu_pd(acc + 4, a1);
#else
    for (int t = 0; t < TW; ++t) acc[t] = 0.0;
    for (uint64_t p = p0; p < p1; ++p) {
        const double w = static_cast<double>(vals[p]);
        const double* xp = xbase + static_cast<std::size_t>(cols[p]) * K + klo;
        for (int t = 0; t < TW; ++t) {
            acc[t] += w * xp[t];  // FMA contraction, if available, is uniform
        }
    }
#endif
}

// Scalar tail for the remaining 1..TW-1 vectors of a row.
template <typename Vals>
inline void row_tail(const Vals& vals, const uint32_t* cols, uint64_t p0,
                     uint64_t p1, const double* xbase, uint32_t K,
                     uint32_t klo, int tw, double* acc) {
    for (int t = 0; t < tw; ++t) acc[t] = 0.0;
    for (uint64_t p = p0; p < p1; ++p) {
        const double w = static_cast<double>(vals[p]);
        const double* xp = xbase + static_cast<std::size_t>(cols[p]) * K + klo;
        for (int t = 0; t < tw; ++t) {
            acc[t] += w * xp[t];
        }
    }
}

// Materialize a contiguous, 8-byte aligned double view of one batch.
// For f64 batches this is a zero-copy pointer; for f32 batches a conversion
// buffer of bones*K doubles is provided by the caller.
struct XView {
    const double* ptr = nullptr;
    std::vector<double> owned;

    void from_f64(const std::vector<double>& x) {
        owned.clear();
        ptr = x.data();
    }
    template <typename T>
    void from(const std::vector<T>& x) {
        owned.resize(x.size());
        for (std::size_t i = 0; i < x.size(); ++i) {
            owned[i] = static_cast<double>(x[i]);
        }
        ptr = owned.data();
    }
};

}  // namespace inner
}  // namespace gsb
