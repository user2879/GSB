#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace gsb {

constexpr double kMissing = std::numeric_limits<double>::quiet_NaN();

enum class ExclusionReason : std::uint8_t {
  MissingEffort = 0,
  LowEffort,
  DuplicateSameDay,
  InvalidStatus,
  MissingRing,
  MissingBatch,
  InvalidDate,
  Count
};

inline const char* exclusionReasonName(ExclusionReason reason) {
  switch (reason) {
    case ExclusionReason::MissingEffort:
      return "missing_effort";
    case ExclusionReason::LowEffort:
      return "low_effort";
    case ExclusionReason::DuplicateSameDay:
      return "duplicate_same_day";
    case ExclusionReason::InvalidStatus:
      return "invalid_status";
    case ExclusionReason::MissingRing:
      return "missing_ring";
    case ExclusionReason::MissingBatch:
      return "missing_batch";
    case ExclusionReason::InvalidDate:
      return "invalid_date";
    default:
      return "unknown";
  }
}

inline std::size_t exclusionReasonIndex(ExclusionReason reason) {
  return static_cast<std::size_t>(reason);
}

struct ExclusionCounts {
  std::uint64_t by_reason[static_cast<std::size_t>(ExclusionReason::Count)]{};

  std::uint64_t total() const {
    std::uint64_t result = 0;
    for (auto value : by_reason) result += value;
    return result;
  }

  void add(ExclusionReason reason, std::uint64_t count = 1) {
    by_reason[exclusionReasonIndex(reason)] += count;
  }
};

struct RoundAggregate {
  std::uint32_t date = 0;
  std::uint64_t records = 0;
  std::uint64_t valid_events = 0;
  std::uint64_t unique_individuals = 0;
  std::vector<double> efforts;
  std::vector<double> planned_efforts;
  double effort_min = 0.0;
  double effort_max = 0.0;
  double effort_sum = 0.0;

  void noteEffort(double effort) {
    if (efforts.empty()) {
      effort_min = effort;
      effort_max = effort;
    } else {
      effort_min = std::min(effort_min, effort);
      effort_max = std::max(effort_max, effort);
    }
    effort_sum += effort;
    efforts.push_back(effort);
  }

  void notePlannedEffort(double effort) { planned_efforts.push_back(effort); }

  double effortMedian() const {
    if (efforts.empty()) return 0.0;
    std::vector<double> copy = efforts;
    const auto middle = copy.begin() + static_cast<std::ptrdiff_t>(copy.size() / 2);
    std::nth_element(copy.begin(), middle, copy.end());
    double value = *middle;
    if (copy.size() % 2 == 0) {
      const auto lower = std::max_element(copy.begin(), middle);
      value = (*lower + value) / 2.0;
    }
    return value;
  }

  double plannedEffortMedian() const {
    if (planned_efforts.empty()) return 0.0;
    std::vector<double> copy = planned_efforts;
    const auto middle = copy.begin() + static_cast<std::ptrdiff_t>(copy.size() / 2);
    std::nth_element(copy.begin(), middle, copy.end());
    double value = *middle;
    if (copy.size() % 2 == 0) {
      const auto lower = std::max_element(copy.begin(), middle);
      value = (*lower + value) / 2.0;
    }
    return value;
  }
};

struct BatchStats {
  std::string id;
  std::uint32_t index = 0;
  std::uint64_t marked_individuals = 0;
  std::uint64_t rows = 0;
  std::uint64_t marking_rows = 0;
  std::uint64_t valid_events = 0;
  std::uint64_t valid_unique_individuals = 0;
  std::uint64_t duplicate_excluded = 0;
  ExclusionCounts exclusions;
  std::unordered_map<std::uint32_t, RoundAggregate> rounds;
  std::uint32_t first_mark_date = 0;
  std::uint32_t first_round_date = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t last_round_date = 0;

  std::uint64_t archived_marked_count = 0;
  bool has_archived_marked_count = false;
  std::uint64_t archived_record_count = 0;
  bool has_archived_record_count = false;
};

struct ArchiveEntry {
  std::string batch_id;
  double equal_round_proportion = kMissing;
  double proportion_sum = 0.0;
  std::uint64_t proportion_count = 0;
  std::uint64_t marked_count = 0;
  bool has_marked_count = false;
  std::uint64_t record_count = 0;
  bool has_record_count = false;
};

struct ReferenceConclusion {
  std::string batch_a;
  std::string batch_b;
  bool different = true;
  std::string raw_conclusion;
};

struct BatchResult {
  std::string id;
  std::uint64_t marked_individuals = 0;
  std::uint64_t valid_events = 0;
  std::uint64_t valid_unique_individuals = 0;
  std::uint64_t planned_rounds = 0;
  std::uint64_t informed_rounds = 0;
  double total_round_effort = 0.0;
  double median_round_effort = 0.0;
  double effective_support = 0.0;
  double effective_coverage = 0.0;
  double recapture_coverage = 0.0;
  double round_coverage = 0.0;
  double exclusion_pressure = 0.0;
  double archive_proportion = kMissing;
  double archive_proportion_source = 0.0;  // 1 = supplied, 0 = derived
  double weighted_proportion_raw = 0.0;
  double weighted_proportion = 0.0;
  double deviation = 0.0;
  double raw_deviation = 0.0;
  double archive_band_applied = 0.0;
  double rate = 0.0;
  double test_rate = 0.0;
  double dispersion = 1.0;
  double log_rate_variance = 0.0;
  bool has_rate_evidence = false;
  bool sparse = false;
  bool below_sufficiency = false;
  std::string direction;
  std::string raw_direction;
  std::string driver;
  std::string explanation;
  std::uint64_t recommended_workdays = 0;
  double recommended_net_hours = 0.0;
  ExclusionCounts exclusions;
  struct RoundPoint {
    std::string date;
    std::uint64_t captures = 0;
    double effort = 0.0;
    double equal_round_proportion = 0.0;
    double effort_standardized_proportion = 0.0;
    bool informed = false;
  };
  std::vector<RoundPoint> completeness_curve;
};

struct PairResult {
  std::string batch_a;
  std::string batch_b;
  double rate_a = 0.0;
  double rate_b = 0.0;
  double log2_ratio = 0.0;
  double z = 0.0;
  double p_value = 1.0;
  double q_value = 1.0;
  bool different = false;
  bool testable = true;
  bool statistical_different = false;
  std::string decision_source = "statistical";
  double model_probability = kMissing;
};

struct AnalysisSummary {
  std::uint64_t total_records = 0;
  std::uint64_t parsed_records = 0;
  std::uint64_t batches = 0;
  std::uint64_t valid_recaptures = 0;
  std::uint64_t excluded_records = 0;
  ExclusionCounts exclusions;
  double coverage_median = 0.0;
  double low_coverage_fraction = 0.0;
  std::uint64_t low_coverage_batches = 0;
  std::uint64_t archive_batches = 0;
  double archive_mae = 0.0;
  double archive_relative_mae = 0.0;
  double small_half_archive_mae = 0.0;
  double large_half_archive_mae = 0.0;
  std::uint64_t archive_direction_up = 0;
  std::uint64_t archive_direction_down = 0;
  std::uint64_t archive_direction_flat = 0;
  std::map<std::string, std::uint64_t> exclusion_totals_by_reason;
  std::uint64_t pairwise_tests = 0;
  std::uint64_t statistical_pair_tests = 0;
  std::uint64_t manual_reference_anchors = 0;
  std::uint64_t different_pairs = 0;
  std::uint64_t reference_pairs = 0;
  std::uint64_t reference_agree = 0;
  std::uint64_t reference_false_positive_pairs = 0;
  std::uint64_t reference_false_negative_pairs = 0;
  std::uint64_t reference_batches_with_false_positive = 0;
  bool reference_available = false;
  bool pair_calibrator_used = false;
  double pair_calibrator_threshold = 0.0;
  double reference_agreement = 0.0;
};

struct AnalysisResult {
  std::vector<BatchResult> batches;
  std::vector<PairResult> differences;
  std::vector<PairResult> all_pairs;
  std::vector<BatchResult> recommendations;
  AnalysisSummary summary;
};

inline double clamp01(double value) {
  if (!std::isfinite(value)) return 0.0;
  return std::max(0.0, std::min(1.0, value));
}

inline double safeLog(double value) {
  return std::log(std::max(value, 1e-12));
}

}  // namespace gsb
