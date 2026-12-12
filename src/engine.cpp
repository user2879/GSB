#include "engine.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include <sys/resource.h>

#include "format.h"

namespace ws {

uint64_t peak_rss_kib() {
  struct rusage ru;
  if (getrusage(RUSAGE_SELF, &ru) != 0) return 0;
  return static_cast<uint64_t>(ru.ru_maxrss);  // Linux: KiB
}

const GroupStats* Summary::find(uint32_t indicator, uint32_t point) const {
  uint64_t key = make_group_key(indicator, point);
  for (const auto& g : groups)
    if (g.first == key) return &g.second;
  return nullptr;
}

Summary summarize(const std::string& batch_path, const EngineOptions& opt,
                  RunStats* stats) {
  auto t0 = std::chrono::steady_clock::now();

  BatchReader reader(batch_path);
  const uint64_t n = reader.nrows();

  int c_point = reader.find_column("point");
  int c_ts = reader.find_column("ts");
  int c_indicator = reader.find_column("indicator");
  int c_value = reader.find_column("value");
  if (c_point < 0 || c_ts < 0 || c_indicator < 0 || c_value < 0)
    throw std::runtime_error(
        "batch file missing required column(s): point/ts/indicator/value");
  int c_null = reader.find_column("null");
  int c_trunc = reader.find_column("trunc");
  int c_scale = reader.find_column("scale");

  const uint64_t chunk = std::max<uint64_t>(opt.chunk_rows, 1);
  std::vector<uint32_t> point_buf(chunk), ts_buf(chunk), indicator_buf(chunk);
  std::vector<double> value_buf(chunk), scale_buf(chunk);
  std::vector<uint8_t> null_buf(chunk), trunc_buf(chunk);

  DedupSet dedup(n);
  std::unordered_map<uint64_t, GroupStats> groups;

  for (uint64_t base = 0; base < n; base += chunk) {
    uint64_t cnt = std::min(chunk, n - base);
    reader.read_rows(c_point, base, cnt, point_buf.data());
    reader.read_rows(c_ts, base, cnt, ts_buf.data());
    reader.read_rows(c_indicator, base, cnt, indicator_buf.data());
    reader.read_rows(c_value, base, cnt, value_buf.data());
    if (c_scale >= 0) reader.read_rows(c_scale, base, cnt, scale_buf.data());
    if (c_null >= 0) reader.read_rows(c_null, base, cnt, null_buf.data());
    if (c_trunc >= 0) reader.read_rows(c_trunc, base, cnt, trunc_buf.data());

    for (uint64_t i = 0; i < cnt; ++i) {
      uint32_t pt = point_buf[i];
      uint32_t ind = indicator_buf[i];
      if (pt > 0xFFFFu || ind > 0xFFFFu)
        throw std::runtime_error("point/indicator code exceeds 16 bits");
      uint64_t gkey = make_group_key(ind, pt);
      GroupStats& g = groups[gkey];

      // 同一采样点同一时刻的重复送样: 仅首条生效, 其余归并。
      uint64_t dkey = make_dedup_key(ind, pt, ts_buf[i]);
      if (dkey == DedupSet::kEmpty)
        throw std::runtime_error("reserved dedup key value in data");
      if (!dedup.insert(dkey)) {
        ++g.dup_count;
        continue;
      }

      if (c_null >= 0 && null_buf[i]) {
        ++g.null_count;  // 空值: 不进数值统计
        continue;
      }
      if (c_trunc >= 0 && trunc_buf[i]) {
        ++g.trunc_count;  // 截断: 不进数值统计
        continue;
      }
      double scale = (c_scale >= 0) ? scale_buf[i] : 1.0;
      g.add(value_buf[i] * scale);  // 归一到指标统一口径
    }
  }

  Summary s;
  s.rows = n;
  s.groups.reserve(groups.size());
  for (auto& kv : groups) s.groups.emplace_back(kv.first, kv.second);
  std::sort(s.groups.begin(), s.groups.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

  if (stats) {
    auto t1 = std::chrono::steady_clock::now();
    stats->rows = n;
    stats->seconds = std::chrono::duration<double>(t1 - t0).count();
    stats->rows_per_sec =
        stats->seconds > 0 ? static_cast<double>(n) / stats->seconds : 0.0;
    stats->peak_rss_kib = peak_rss_kib();
  }
  return s;
}

}  // namespace ws
