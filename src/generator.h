#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "expected.h"

namespace ws {

struct GenOptions {
  uint64_t rows = 1000000;
  uint32_t indicators = 50;
  uint32_t points = 500;
  uint32_t ts_range = 1440;      // 采样时刻取值范围 (当日分钟)
  double null_ratio = 0.05;      // 空值记录占比
  double trunc_ratio = 0.02;     // 截断记录占比
  double dup_ratio = 0.10;       // 重复送样占比 (同 indicator/point/ts 再送)
  uint32_t extra_cols = 0;       // 混入的无关列数
  uint64_t seed = 42;
  // 场景: normal / all-null / single-row / all-trunc
  std::string scenario = "normal";
};

// 依据原始采样记录独立核定期望清单的简单实现 (与统计引擎分离):
// 逐条遍历生成记录, 用 std::map/std::set 直接归约。
// 同时把批次以列式文件写出。
void generate_batch(const GenOptions& opt, const std::string& batch_path,
                    const std::string& expected_path);

}  // namespace ws
