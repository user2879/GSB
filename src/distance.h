#pragma once
#include "common.h"

namespace knn {

i64 sq_dist_scalar_i16(const i16* a, const i16* b, int n);
i64 sq_dist_scalar_i32(const i32* a, const i32* b, int n);
i64 dot_scalar_i16(const i16* feat, const i16* weights, int n);
i64 dot_scalar_i32(const i32* feat, const i16* weights, int n);

i64 sq_dist_avx2_i16(const i16* a, const i16* b, int n);
i64 dot_avx2_i16(const i16* feat, const i16* weights, int n);

bool cpu_has_avx2();
bool i16_distance_safe();
void set_i16_distance_safe(bool safe);

i64 sq_dist_i16(const i16* a, const i16* b, int n);
i64 dot_i16(const i16* feat, const i16* weights, int n);

}  // namespace knn
