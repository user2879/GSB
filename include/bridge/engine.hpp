#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "bridge/config.hpp"
#include "bridge/grid.hpp"
#include "bridge/report.hpp"
#include "bridge/table.hpp"

namespace bridge {

struct EngineOptions {
  const Grid* grid = nullptr;
  const TableSpec* queries = nullptr;
  const TableSpec* references = nullptr;
  ScopeConfig config;
  std::string output_dir;
  bool write_outputs = true;
};

struct BatchRunResult {
  std::string batch_id;
  std::uint64_t point_count = 0;
  double elapsed_ms = 0.0;
  BatchErrorReport report;
};

struct RunResult {
  std::vector<BatchRunResult> batches;
  std::uint64_t total_points = 0;
  std::uint64_t total_compared = 0;
  std::uint64_t total_within_tight = 0;
  std::uint64_t total_within_loose = 0;
  std::uint64_t total_overlimit = 0;
  std::uint64_t total_out_of_range = 0;
  std::uint64_t total_invalid_input = 0;
  std::uint64_t total_non_finite = 0;
  std::uint64_t total_reference_missing = 0;
  double p95_ms = 0.0;
  double max_batch_ms = 0.0;
  double slowest_over_p95 = 0.0;
  bool reference_evaluated = false;
  bool accuracy_pass = false;
  std::size_t peak_rss_bytes = 0;
  std::size_t current_rss_bytes = 0;
  std::size_t input_logical_bytes = 0;
  double peak_rss_mib = 0.0;
  double current_rss_mib = 0.0;
  double input_baseline_mib = 0.0;
  double working_increment_mib = 0.0;
  bool latency_pass = false;
  bool working_increment_pass = false;
  bool boundary_pass = false;
  bool resource_pass = false;
  bool tier_a_pass = false;
  bool tier_b_pass = false;
  bool pass = false;
  std::string summary_path;
  std::string coefficients_path;
  std::string batch_summary_path;
  std::string overlimits_path;
};

RunResult run_engine(const EngineOptions& options);

}  // namespace bridge
