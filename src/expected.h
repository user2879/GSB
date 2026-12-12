#pragma once

#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

#include "engine.h"

namespace ws {

// 化验室独立核定的逐 (指标, 采样点) 期望统计。
// has_value=false 时 mean/min/max 无定义, 序列化为 "NA"。
struct ExpectedGroup {
  uint32_t indicator = 0;
  uint32_t point = 0;
  uint64_t valid_count = 0;
  uint64_t null_count = 0;
  uint64_t trunc_count = 0;
  bool has_value = false;
  double sum = 0.0;
  double mean = 0.0;
  double min = 0.0;
  double max = 0.0;
};

// CSV 表头: indicator,point,valid_count,null_count,trunc_count,sum,mean,min,max
std::vector<ExpectedGroup> load_expected(const std::string& path);

// 将统计摘要按期望清单同一 schema 写出。
void write_summary_csv(const Summary& s, std::ostream& os);

// 逐组比对摘要与期望清单, 返回不一致分组数。
// 计数精确相等; 数值在相对误差 1e-9 (或绝对误差 1e-12) 内视为一致;
// 缺失结论 (NA) 必须双方一致。不一致明细 (前 max_print 条) 写入 os。
uint64_t compare_summary(const Summary& s,
                         const std::vector<ExpectedGroup>& expected,
                         std::ostream& os, size_t max_print = 10);

}  // namespace ws
