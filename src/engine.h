#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "stats.h"

namespace ws {

struct Summary {
  // 按 (indicator, point) 升序排列。
  std::vector<std::pair<uint64_t, GroupStats>> groups;  // key = make_group_key
  uint64_t rows = 0;

  const GroupStats* find(uint32_t indicator, uint32_t point) const;
};

struct RunStats {
  uint64_t rows = 0;
  double seconds = 0.0;
  double rows_per_sec = 0.0;
  uint64_t peak_rss_kib = 0;
};

struct EngineOptions {
  uint64_t chunk_rows = 1 << 20;  // 每块行数, 控制常驻内存
};

// 流式归约整个批次文件, 输出逐组统计摘要。
Summary summarize(const std::string& batch_path, const EngineOptions& opt,
                  RunStats* stats);

// 当前进程峰值常驻内存 (KiB)。
uint64_t peak_rss_kib();

}  // namespace ws
