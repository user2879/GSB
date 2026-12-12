#pragma once
#include "common.h"

namespace knn {

constexpr u8 DEG_ZERO = 0x01;
constexpr u8 DUPLICATE = 0x02;
constexpr u8 NEAR_DUP = 0x04;
constexpr u8 SINGLETON = 0x08;
constexpr u8 NORMAL = 0x00;

constexpr i64 NEAR_DUP_R2 = 1000;

struct Projection {
  int scale = PROJ_SCALE;
  std::vector<i16> weights;  // DIM_PROJ * DIM_FULL, row major
  bool all_i16 = true;
};

struct Dataset {
  int n = 0;
  bool use16 = true;
  std::vector<i16> feat16;          // n * DIM_FULL
  std::vector<i32> feat32;          // n * DIM_FULL (fallback)
  std::vector<i32> batch;           // n
  std::vector<u8> disposition;      // n
  std::vector<i32> projected;       // n * DIM_PROJ
  std::vector<i32> feature_sum;     // n, bucket prefilter

  const i16* ptr16(int id) const { return feat16.data() + static_cast<size_t>(id) * DIM_FULL; }
  const i32* ptr32(int id) const { return feat32.data() + static_cast<size_t>(id) * DIM_FULL; }
  const i32* proj(int id) const { return projected.data() + static_cast<size_t>(id) * DIM_PROJ; }
  bool excluded(int id) const { return (disposition[id] & DEG_ZERO) != 0; }
};

Dataset load_features(const std::string& path);
Projection load_projection(const std::string& path);
std::vector<i32> load_query_features(const std::string& path, int& qout, bool& use16);
std::vector<i64> load_thresholds(const std::string& path, int expected_q);

void compute_projections(Dataset& ds, const Projection& proj);
void classify_dispositions(Dataset& ds, i64 near_dup_r2 = NEAR_DUP_R2);
std::string disposition_text(u8 flags);
void save_disposition_csv(const Dataset& ds, const std::string& path);

i64 full_distance(const Dataset& ds, int id, const i16* q16, const i32* q32);
i64 projected_distance(const Dataset& ds, int id, const i32* query_proj);

}  // namespace knn
