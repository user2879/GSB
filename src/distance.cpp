#include "distance.h"

#include <cstdlib>
#include <cstring>
#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#include <cpuid.h>
#endif

namespace knn {

namespace {
bool g_i16_safe = true;
}

void set_i16_distance_safe(bool safe) { g_i16_safe = safe; }
bool i16_distance_safe() { return g_i16_safe; }

i64 sq_dist_scalar_i16(const i16* a, const i16* b, int n) {
  i64 acc = 0;
  for (int i = 0; i < n; ++i) {
    i32 d = static_cast<i32>(a[i]) - static_cast<i32>(b[i]);
    acc += static_cast<i64>(d) * d;
  }
  return acc;
}

i64 sq_dist_scalar_i32(const i32* a, const i32* b, int n) {
  i64 acc = 0;
  for (int i = 0; i < n; ++i) {
    i64 d = static_cast<i64>(a[i]) - static_cast<i64>(b[i]);
    acc += d * d;
  }
  return acc;
}

i64 dot_scalar_i16(const i16* feat, const i16* weights, int n) {
  i64 acc = 0;
  for (int i = 0; i < n; ++i) {
    acc += static_cast<i64>(feat[i]) * static_cast<i64>(weights[i]);
  }
  return acc;
}

i64 dot_scalar_i32(const i32* feat, const i16* weights, int n) {
  i64 acc = 0;
  for (int i = 0; i < n; ++i) {
    acc += static_cast<i64>(feat[i]) * static_cast<i64>(weights[i]);
  }
  return acc;
}

bool cpu_has_avx2() {
#if defined(__x86_64__) || defined(__i386__)
  unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
  if (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) {
    return (ebx & bit_AVX2) != 0;
  }
#endif
  return false;
}

#if defined(__AVX2__)
i64 sq_dist_avx2_i16(const i16* a, const i16* b, int n) {
  __m256i acc = _mm256_setzero_si256();
  int i = 0;
  for (; i + 16 <= n; i += 16) {
    __m256i va = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + i));
    __m256i vb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i));
    __m256i lo_a = _mm256_cvtepi16_epi32(_mm256_castsi256_si128(va));
    __m256i hi_a = _mm256_cvtepi16_epi32(_mm256_extracti128_si256(va, 1));
    __m256i lo_b = _mm256_cvtepi16_epi32(_mm256_castsi256_si128(vb));
    __m256i hi_b = _mm256_cvtepi16_epi32(_mm256_extracti128_si256(vb, 1));
    __m256i dlo = _mm256_sub_epi32(lo_a, lo_b);
    __m256i dhi = _mm256_sub_epi32(hi_a, hi_b);
    acc = _mm256_add_epi32(acc, _mm256_mullo_epi32(dlo, dlo));
    acc = _mm256_add_epi32(acc, _mm256_mullo_epi32(dhi, dhi));
  }
  alignas(32) i32 lanes[8];
  _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), acc);
  i64 sum = 0;
  for (int k = 0; k < 8; ++k) sum += lanes[k];
  for (; i < n; ++i) {
    i32 d = static_cast<i32>(a[i]) - static_cast<i32>(b[i]);
    sum += static_cast<i64>(d) * d;
  }
  return sum;
}

i64 dot_avx2_i16(const i16* feat, const i16* weights, int n) {
  __m256i acc = _mm256_setzero_si256();
  int i = 0;
  for (; i + 16 <= n; i += 16) {
    __m256i vf = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(feat + i));
    __m256i vw = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(weights + i));
    __m256i lo_f = _mm256_cvtepi16_epi32(_mm256_castsi256_si128(vf));
    __m256i hi_f = _mm256_cvtepi16_epi32(_mm256_extracti128_si256(vf, 1));
    __m256i lo_w = _mm256_cvtepi16_epi32(_mm256_castsi256_si128(vw));
    __m256i hi_w = _mm256_cvtepi16_epi32(_mm256_extracti128_si256(vw, 1));
    acc = _mm256_add_epi32(acc, _mm256_mullo_epi32(lo_f, lo_w));
    acc = _mm256_add_epi32(acc, _mm256_mullo_epi32(hi_f, hi_w));
  }
  alignas(32) i32 lanes[8];
  _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), acc);
  i64 sum = 0;
  for (int k = 0; k < 8; ++k) sum += lanes[k];
  for (; i < n; ++i) {
    sum += static_cast<i64>(feat[i]) * static_cast<i64>(weights[i]);
  }
  return sum;
}
#else
i64 sq_dist_avx2_i16(const i16*, const i16*, int) { return 0; }
i64 dot_avx2_i16(const i16*, const i16*, int) { return 0; }
#endif

i64 sq_dist_i16(const i16* a, const i16* b, int n) {
#if defined(__AVX2__)
  if (g_i16_safe && cpu_has_avx2()) return sq_dist_avx2_i16(a, b, n);
#endif
  return sq_dist_scalar_i16(a, b, n);
}

i64 dot_i16(const i16* feat, const i16* weights, int n) {
#if defined(__AVX2__)
  if (g_i16_safe && cpu_has_avx2()) return dot_avx2_i16(feat, weights, n);
#endif
  return dot_scalar_i16(feat, weights, n);
}

}  // namespace knn
