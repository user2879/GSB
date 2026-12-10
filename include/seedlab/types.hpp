#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace seedlab {

struct Observation {
  std::string batch_id;
  std::string source;
  int source_line = 0;
  std::size_t source_order = 0;

  bool has_day = false;
  long long day = -1;
  std::string date;

  bool has_storage_days = false;
  long long storage_days = -1;

  long long germinated = -1;
  long long sample_size = -1;
  std::string temperature;

  std::map<std::string, std::string> attributes;
};

struct ReferenceValue {
  std::string batch_id;
  double value = 0.0;
  std::string source;
  int source_line = 0;
};

struct LoadedData {
  std::vector<Observation> observations;
  std::vector<ReferenceValue> references;
  std::vector<std::string> warnings;
};

struct KernelOptions {
  double confidence = 0.95;
  int min_observation_days = 30;
  long long min_total_samples = 1000;
  long long min_median_sample = 50;
  int min_post_shift_days = 10;
  long long min_post_shift_samples = 200;
  long long zero_sparse_sample = 100;
  int interruption_min_gap_days = 2;
};

struct Event {
  std::string batch_id;
  std::string type;
  int observation_index = 0;
  long long day = -1;
  long long start_day = -1;
  long long end_day = -1;
  long long gap_days = 0;
  long long from_sample = -1;
  long long to_sample = -1;
  std::string detail;
};

struct DailyPoint {
  int observation_index = 0;
  long long day = -1;
  std::string date;
  long long storage_days = -1;
  std::string temperature;
  long long germinated = 0;
  long long sample_size = 0;
  double raw_rate = 0.0;
  double estimate = 0.0;
  double lower = 0.0;
  double upper = 0.0;
  int regime_id = 0;
  bool scale_change = false;
  bool interruption_before = false;
  long long gap_days = 0;
};

struct BatchResult {
  std::string batch_id;
  std::vector<DailyPoint> daily;
  std::vector<Event> events;

  double estimate = 0.0;
  double lower = 0.0;
  double upper = 0.0;
  double confidence = 0.95;

  int observation_count = 0;
  long long total_germinated = 0;
  long long total_samples = 0;
  long long min_sample = 0;
  long long median_sample = 0;
  long long max_sample = 0;
  long long last_sample = 0;
  long long first_day = -1;
  long long last_day = -1;
  long long span_days = 0;

  bool all_zero = false;
  bool single_observation = false;
  bool late_full_germination = false;
  int scale_change_count = 0;
  int interruption_count = 0;
  int last_shift_index = -1;
  int post_shift_days = 0;
  long long post_shift_samples = 0;

  bool needs_sampling = false;
  std::vector<std::string> reasons;
  std::string sufficiency = "sufficient";

  bool has_reference = false;
  double reference = 0.0;
  bool covered = false;
  double abs_error = 0.0;
};

struct EvaluationReport {
  int compared_batches = 0;
  double mae = std::numeric_limits<double>::quiet_NaN();
  double coverage = std::numeric_limits<double>::quiet_NaN();
  double kendall_tau_b = std::numeric_limits<double>::quiet_NaN();
  int covered_count = 0;
  int tie_pairs_x = 0;
  int tie_pairs_y = 0;
};

struct RunSummary {
  int batch_count = 0;
  int observation_count = 0;
  int reference_count = 0;
  double elapsed_seconds = 0.0;
  long long peak_rss_kib = 0;
  EvaluationReport evaluation;
  std::vector<std::string> output_files;
};

}  // namespace seedlab
