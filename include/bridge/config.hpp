#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "bridge/grid.hpp"
#include "bridge/report.hpp"
#include "bridge/table.hpp"

namespace bridge {

struct SizeRange {
  bool enabled = false;
  std::uint64_t min = 0;
  std::uint64_t max = 0;
};

struct ScopeConfig {
  SizeRange temperature_nodes;
  SizeRange traffic_nodes;
  SizeRange age_nodes;
  SizeRange batch_points;
  SizeRange batch_count;

  std::size_t overlimit_cap = 4096;
  std::size_t worker_threads = 0;
  ErrorPolicy error_policy;
  double p95_limit_ms = 180.0;
  double max_batch_factor = 2.5;
  double rss_tier_a_mib = 200.0;
  double rss_tier_b_mib = 340.0;
  double max_increment_mib = 64.0;

  static ScopeConfig defaults();
  static ScopeConfig load(const std::string& path);

  void validate_grid(const Grid& grid) const;
  void validate_batches(const TableSpec& query) const;
  bool enforce_scope() const noexcept;
};

}  // namespace bridge
