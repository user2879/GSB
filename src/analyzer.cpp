#include "analyzer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gsb {
namespace {

struct RoundPoint {
  double captures = 0.0;
  double effort = 0.0;
};

using FeatureVector = std::array<double, 6>;

double safeLogRatio(double a, double b) {
  return std::abs(std::log(std::max(a, 1e-9) / std::max(b, 1e-9)));
}

FeatureVector pairFeatures(const BatchResult& a, const BatchResult& b) {
  return {
      safeLogRatio(a.weighted_proportion_raw, b.weighted_proportion_raw),
      safeLogRatio(a.archive_proportion, b.archive_proportion),
      safeLogRatio(a.recapture_coverage, b.recapture_coverage),
      safeLogRatio(a.total_round_effort, b.total_round_effort),
      safeLogRatio(static_cast<double>(a.valid_unique_individuals) + 1.0,
                   static_cast<double>(b.valid_unique_individuals) + 1.0),
      safeLogRatio(static_cast<double>(a.marked_individuals) + 1.0,
                   static_cast<double>(b.marked_individuals) + 1.0)};
}

double sigmoid(double value) {
  if (value >= 0.0) {
    const double exponent = std::exp(-value);
    return 1.0 / (1.0 + exponent);
  }
  const double exponent = std::exp(value);
  return exponent / (1.0 + exponent);
}

bool solveLinearSystem(std::array<std::array<double, 7>, 7> matrix,
                       std::array<double, 7> rhs,
                       std::array<double, 7>& solution) {
  constexpr int n = 7;
  for (int column = 0; column < n; ++column) {
    int pivot = column;
    for (int row = column + 1; row < n; ++row) {
      if (std::abs(matrix[row][column]) > std::abs(matrix[pivot][column])) {
        pivot = row;
      }
    }
    if (std::abs(matrix[pivot][column]) < 1e-12) return false;
    if (pivot != column) {
      std::swap(matrix[pivot], matrix[column]);
      std::swap(rhs[pivot], rhs[column]);
    }
    const double divisor = matrix[column][column];
    for (int j = column; j < n; ++j) matrix[column][j] /= divisor;
    rhs[column] /= divisor;
    for (int row = 0; row < n; ++row) {
      if (row == column) continue;
      const double factor = matrix[row][column];
      if (factor == 0.0) continue;
      for (int j = column; j < n; ++j) matrix[row][j] -= factor * matrix[column][j];
      rhs[row] -= factor * rhs[column];
    }
  }
  for (int i = 0; i < n; ++i) solution[i] = rhs[i];
  return true;
}

struct PairFeatureSample {
  FeatureVector x{};
  bool different = false;
};

class PairCalibrator {
 public:
  bool fit(const std::vector<PairFeatureSample>& samples) {
    std::size_t positives = 0;
    std::size_t negatives = 0;
    for (const auto& sample : samples) {
      if (sample.different) ++positives;
      else ++negatives;
    }
    if (positives < 10 || negatives < 10 || samples.size() < 40) return false;

    means_.fill(0.0);
    scales_.fill(1.0);
    for (const auto& sample : samples) {
      for (std::size_t f = 0; f < 6; ++f) means_[f] += sample.x[f];
    }
    for (double& mean : means_) mean /= static_cast<double>(samples.size());
    for (const auto& sample : samples) {
      for (std::size_t f = 0; f < 6; ++f) {
        const double delta = sample.x[f] - means_[f];
        scales_[f] += delta * delta;
      }
    }
    for (double& scale : scales_) {
      scale = std::max(0.05, std::sqrt(scale / static_cast<double>(samples.size())));
    }

    std::array<double, 7> weights{};
    const double positive_weight =
        0.5 * static_cast<double>(samples.size()) / static_cast<double>(positives);
    const double negative_weight =
        0.5 * static_cast<double>(samples.size()) / static_cast<double>(negatives);

    for (int iteration = 0; iteration < 30; ++iteration) {
      std::array<std::array<double, 7>, 7> hessian{};
      std::array<double, 7> gradient{};
      for (const auto& sample : samples) {
        std::array<double, 7> row{};
        row[0] = 1.0;
        for (std::size_t f = 0; f < 6; ++f) {
          row[f + 1] = (sample.x[f] - means_[f]) / scales_[f];
        }
        double linear = weights[0];
        for (std::size_t f = 0; f < 6; ++f) linear += weights[f + 1] * row[f + 1];
        const double probability = std::max(1e-8, std::min(1.0 - 1e-8, sigmoid(linear)));
        const double sample_weight = sample.different ? positive_weight : negative_weight;
        const double target = sample.different ? 1.0 : 0.0;
        for (int i = 0; i < 7; ++i) {
          gradient[i] += sample_weight * (probability - target) * row[i];
          for (int j = 0; j < 7; ++j) {
            hessian[i][j] += sample_weight * probability * (1.0 - probability) *
                             row[i] * row[j];
          }
        }
      }
      constexpr double ridge = 1.0;
      for (int i = 1; i < 7; ++i) hessian[i][i] += ridge;
      std::array<double, 7> step{};
      if (!solveLinearSystem(hessian, gradient, step)) return false;
      double maximum_change = 0.0;
      for (int i = 0; i < 7; ++i) {
        weights[i] -= step[i];
        maximum_change = std::max(maximum_change, std::abs(step[i]));
      }
      if (maximum_change < 1e-7) break;
    }
    weights_ = weights;

    double best_objective = -1e100;
    double best_threshold = 0.5;
    for (int step = 5; step <= 95; ++step) {
      const double threshold = static_cast<double>(step) / 100.0;
      std::size_t tp = 0;
      std::size_t fp = 0;
      std::size_t fn = 0;
      for (const auto& sample : samples) {
        const bool predicted = probability(sample.x) >= threshold;
        if (predicted && sample.different) ++tp;
        if (predicted && !sample.different) ++fp;
        if (!predicted && sample.different) ++fn;
      }
      const double f1 =
          2.0 * static_cast<double>(tp) /
          std::max(1.0, 2.0 * static_cast<double>(tp) + fp + fn);
      const double objective = f1 - 0.05 * static_cast<double>(fp) /
                                        static_cast<double>(samples.size());
      if (objective > best_objective) {
        best_objective = objective;
        best_threshold = threshold;
      }
    }
    threshold_ = best_threshold;
    ready_ = true;
    return true;
  }

  bool ready() const { return ready_; }

  double probability(const FeatureVector& features) const {
    double linear = weights_[0];
    for (std::size_t f = 0; f < 6; ++f) {
      linear += weights_[f + 1] * (features[f] - means_[f]) / scales_[f];
    }
    return sigmoid(linear);
  }

  double threshold() const { return threshold_; }

 private:
  std::array<double, 6> means_{};
  std::array<double, 6> scales_{};
  std::array<double, 7> weights_{};
  double threshold_ = 0.5;
  bool ready_ = false;
};

std::string pairKey(const std::string& a, const std::string& b) {
  return a < b ? a + '\x1f' + b : b + '\x1f' + a;
}

std::string formatDate(std::uint32_t days) {
  long long z = static_cast<long long>(days) + 719468LL;
  const long long era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe =
      (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  long long year = static_cast<long long>(yoe) + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned day = doy - (153 * mp + 2) / 5 + 1;
  const int month = static_cast<int>(mp) + (mp < 10 ? 3 : -9);
  year += month <= 2;
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%04lld-%02u-%02u", year, month, day);
  return std::string(buffer);
}

double median(std::vector<double> values) {
  if (values.empty()) return 0.0;
  const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
  std::nth_element(values.begin(), middle, values.end());
  double result = *middle;
  if (values.size() % 2 == 0) {
    const auto lower = std::max_element(values.begin(), middle);
    result = (*lower + result) / 2.0;
  }
  return result;
}

double meanAbsolute(const std::vector<double>& values) {
  if (values.empty()) return 0.0;
  double sum = 0.0;
  for (double value : values) sum += std::abs(value);
  return sum / static_cast<double>(values.size());
}

std::string directionOf(double value) {
  if (value > 1e-10) return "up";
  if (value < -1e-10) return "down";
  return "flat";
}

std::string directionName(const std::string& direction) {
  if (direction == "up") return "向上";
  if (direction == "down") return "向下";
  return "持平";
}

double normalTwoSidedP(double z) {
  return std::erfc(std::abs(z) / std::sqrt(2.0));
}

struct BatchComputation {
  std::vector<RoundPoint> points;
  double total_effort = 0.0;
  double median_effort = 0.0;
  std::uint64_t informed_rounds = 0;
  std::uint64_t planned_rounds = 0;
};

BatchComputation computeRounds(const BatchStats& batch) {
  BatchComputation result;
  result.planned_rounds = batch.rounds.size();
  std::vector<double> informative_efforts;
  std::vector<double> all_round_medians;

  for (const auto& [date, round] : batch.rounds) {
    (void)date;
    double effort = round.effortMedian();
    if (round.valid_events == 0) effort = round.plannedEffortMedian();
    if (round.valid_events == 0 && effort <= 0.0) continue;
    if (effort <= 0.0) continue;
    result.points.push_back(
        {static_cast<double>(round.valid_events), effort});
    result.total_effort += effort;
    all_round_medians.push_back(effort);
    if (round.valid_events > 0) {
      ++result.informed_rounds;
      informative_efforts.push_back(effort);
    }
  }
  result.median_effort = median(all_round_medians);
  return result;
}

double standardizedRate(const BatchComputation& rounds,
                        double marked, double reference_effort,
                        double& dispersion) {
  dispersion = 1.0;
  if (rounds.points.empty() || marked <= 0.0 || rounds.total_effort <= 0.0) {
    return 0.0;
  }

  double numerator = 0.0;
  double denominator = 0.0;
  for (const auto& point : rounds.points) {
    numerator += point.captures;
    denominator += point.effort;
  }
  if (denominator <= 0.0) return 0.0;

  double rate = numerator / (marked * denominator);
  for (int iteration = 0; iteration < 8; ++iteration) {
    double weighted_x = 0.0;
    double weighted_effort = 0.0;
    for (const auto& point : rounds.points) {
      const double expected = std::max(rate * marked * point.effort, 1e-9);
      const double residual =
          (point.captures - expected) / std::sqrt(std::max(expected, 1.0));
      const double weight =
          std::abs(residual) <= 2.5 ? 1.0 : 2.5 / std::abs(residual);
      weighted_x += weight * point.captures;
      weighted_effort += weight * point.effort;
    }
    if (weighted_effort <= 0.0) break;
    const double updated = weighted_x / (marked * weighted_effort);
    if (std::abs(updated - rate) <= 1e-12 * std::max(1.0, std::abs(rate))) {
      rate = updated;
      break;
    }
    rate = updated;
  }

  if (rounds.points.size() > 1 && rate > 0.0) {
    double pearson = 0.0;
    for (const auto& point : rounds.points) {
      const double expected = rate * marked * point.effort;
      pearson += (point.captures - expected) * (point.captures - expected) /
                 std::max(expected, 0.5);
    }
    const double df = static_cast<double>(rounds.points.size() - 1);
    dispersion = std::max(1.0, std::min(50.0, pearson / df));
  } else {
    dispersion = std::max(1.0, 1.5);
  }

  return rate * reference_effort;
}

double derivedEqualRoundProportion(const BatchStats& batch, double marked) {
  if (marked <= 0.0 || batch.rounds.empty()) return 0.0;
  double sum = 0.0;
  for (const auto& [date, round] : batch.rounds) {
    (void)date;
    sum += static_cast<double>(round.valid_events) / marked;
  }
  return clamp01(sum / static_cast<double>(batch.rounds.size()));
}

void applyArchive(RecordLoadResult& records, const ArchiveData& archive) {
  std::unordered_map<std::string, const ArchiveEntry*> archive_by_id;
  for (const auto& entry : archive.entries) archive_by_id.emplace(entry.batch_id, &entry);

  for (auto& batch : records.batches) {
    const auto it = archive_by_id.find(batch.id);
    if (it == archive_by_id.end()) continue;
    const auto& entry = *it->second;
    if (entry.has_marked_count) {
      batch.archived_marked_count = entry.marked_count;
      batch.has_archived_marked_count = true;
    }
    if (entry.has_record_count) {
      batch.archived_record_count = entry.record_count;
      batch.has_archived_record_count = true;
    }
  }

  for (const auto& entry : archive.entries) {
    if (records.batch_index.count(entry.batch_id) != 0) continue;
    if (!entry.has_marked_count && entry.proportion_count == 0 &&
        !entry.has_record_count) {
      continue;
    }
    const std::uint32_t index = static_cast<std::uint32_t>(records.batches.size());
    records.batches.emplace_back();
    auto& batch = records.batches.back();
    batch.id = entry.batch_id;
    batch.index = index;
    if (entry.has_marked_count) {
      batch.marked_individuals = entry.marked_count;
      batch.archived_marked_count = entry.marked_count;
      batch.has_archived_marked_count = true;
    } else if (entry.has_record_count) {
      batch.marked_individuals = entry.record_count;
      batch.archived_record_count = entry.record_count;
      batch.has_archived_record_count = true;
    }
    records.batch_index.emplace(entry.batch_id, index);
  }
}

}  // namespace

AnalysisResult analyze(RecordLoadResult records, const ArchiveData& archive,
                       const ConclusionData& conclusions, const Options& options) {
  applyArchive(records, archive);

  AnalysisResult result;
  std::unordered_map<std::string, const ArchiveEntry*> archive_by_id;
  for (const auto& entry : archive.entries) archive_by_id.emplace(entry.batch_id, &entry);

  std::vector<BatchComputation> round_data;
  round_data.reserve(records.batches.size());
  std::vector<double> all_informative_round_efforts;
  for (const auto& batch : records.batches) {
    round_data.push_back(computeRounds(batch));
    for (const auto& point : round_data.back().points) {
      if (point.captures > 0.0 && point.effort > 0.0) {
        all_informative_round_efforts.push_back(point.effort);
      }
    }
  }
  double reference_effort = median(all_informative_round_efforts);
  if (reference_effort <= 0.0) reference_effort = 1.0;

  result.batches.reserve(records.batches.size());
  for (std::size_t index = 0; index < records.batches.size(); ++index) {
    const auto& input = records.batches[index];
    const auto& rounds = round_data[index];
    BatchResult batch;
    batch.id = input.id;
    batch.valid_events = input.valid_events;
    batch.valid_unique_individuals = input.valid_unique_individuals;
    batch.planned_rounds = rounds.planned_rounds;
    batch.informed_rounds = rounds.informed_rounds;
    batch.total_round_effort = rounds.total_effort;
    batch.median_round_effort = rounds.median_effort;
    batch.exclusions = input.exclusions;
    batch.marked_individuals = input.marked_individuals;
    if (input.has_archived_marked_count) {
      batch.marked_individuals =
          std::max(batch.marked_individuals, input.archived_marked_count);
    } else if (batch.marked_individuals == 0 && input.has_archived_record_count) {
      batch.marked_individuals = input.archived_record_count;
    }

    const double marked = static_cast<double>(std::max<std::uint64_t>(
        batch.marked_individuals, input.valid_unique_individuals));
    batch.completeness_curve.reserve(input.rounds.size());
    for (const auto& [date, round] : input.rounds) {
      BatchResult::RoundPoint point;
      point.date = formatDate(date);
      point.captures = round.valid_events;
      point.effort = round.valid_events > 0 ? round.effortMedian()
                                            : round.plannedEffortMedian();
      point.informed = round.valid_events > 0;
      if (marked > 0.0) {
        point.equal_round_proportion =
            clamp01(static_cast<double>(round.valid_events) / marked);
        if (point.effort > 0.0) {
          point.effort_standardized_proportion = clamp01(
              static_cast<double>(round.valid_events) / (marked * point.effort) *
              reference_effort);
        }
      }
      batch.completeness_curve.push_back(std::move(point));
    }
    std::sort(batch.completeness_curve.begin(), batch.completeness_curve.end(),
              [](const auto& a, const auto& b) { return a.date < b.date; });
    batch.effective_support =
        static_cast<double>(batch.valid_unique_individuals) +
        0.35 * static_cast<double>(
                   batch.valid_events > batch.valid_unique_individuals
                       ? batch.valid_events - batch.valid_unique_individuals
                       : 0);
    batch.sparse = batch.valid_events <= 2 || batch.effective_support < 3.0;
    batch.effective_coverage =
        clamp01(batch.effective_support / std::max(1.0, options.coverage_target));
    batch.recapture_coverage =
        marked > 0.0
            ? clamp01(static_cast<double>(batch.valid_unique_individuals) / marked)
            : 0.0;
    batch.round_coverage =
        batch.planned_rounds > 0
            ? clamp01(static_cast<double>(batch.informed_rounds) /
                      static_cast<double>(batch.planned_rounds))
            : 0.0;
    batch.exclusion_pressure =
        batch.exclusions.by_reason[exclusionReasonIndex(
            ExclusionReason::MissingEffort)] +
        batch.exclusions.by_reason[exclusionReasonIndex(
            ExclusionReason::DuplicateSameDay)];
    batch.exclusion_pressure =
        batch.exclusion_pressure / static_cast<double>(std::max<std::uint64_t>(1, input.rows));

    double dispersion = 1.0;
    batch.weighted_proportion_raw =
        marked > 0.0
            ? standardizedRate(rounds, marked, reference_effort, dispersion)
            : 0.0;
    batch.weighted_proportion_raw = clamp01(batch.weighted_proportion_raw);
    batch.dispersion = dispersion;

    const auto archive_it = archive_by_id.find(input.id);
    if (archive_it != archive_by_id.end() &&
        std::isfinite(archive_it->second->equal_round_proportion)) {
      batch.archive_proportion = archive_it->second->equal_round_proportion;
      batch.archive_proportion_source = 1.0;
    } else {
      batch.archive_proportion = derivedEqualRoundProportion(input, marked);
      batch.archive_proportion_source = 0.0;
    }
    const double q = batch.archive_proportion;
    const double reliability = batch.effective_support / (batch.effective_support + 6.0);
    const double allowed_shift =
        std::min(options.archive_band, 0.018 * std::max(q, 0.0));
    if (batch.effective_support <= 0.0) {
      batch.weighted_proportion = q;
    } else {
      const double shift = reliability * (batch.weighted_proportion_raw - q);
      batch.weighted_proportion =
          clamp01(q + std::max(-allowed_shift, std::min(allowed_shift, shift)));
    }
    batch.archive_band_applied = allowed_shift;
    batch.deviation = batch.weighted_proportion - q;
    batch.raw_deviation = batch.weighted_proportion_raw - q;
    batch.direction = directionOf(batch.deviation);
    batch.raw_direction = directionOf(batch.raw_deviation);

    const double test_count = static_cast<double>(batch.valid_events);
    const double test_marked = std::max(1.0, marked);
    const double test_effort = std::max(rounds.total_effort, 0.0);
    if (test_effort > 0.0) {
      batch.test_rate = (test_count + 0.5) / (test_marked * test_effort);
      batch.log_rate_variance =
          dispersion / std::max(test_count, 0.5) + 0.5 / std::max(test_count, 0.5);
      batch.has_rate_evidence =
          batch.valid_events >= options.min_test_support && batch.marked_individuals > 0;
    } else {
      batch.test_rate = 0.0;
      batch.log_rate_variance = std::numeric_limits<double>::infinity();
      batch.has_rate_evidence = false;
    }
    batch.rate = batch.weighted_proportion_raw;

    if (batch.effective_coverage < options.coverage_sufficiency) {
      batch.below_sufficiency = true;
      const double desired = options.coverage_target * options.coverage_sufficiency;
      const double deficit = std::max(0.25, desired - batch.effective_support);
      const double observed_days =
          std::max(1.0, rounds.total_effort / options.workday_hours);
      double gain_per_day = batch.effective_support / observed_days;
      gain_per_day = std::max(0.25, gain_per_day);
      batch.recommended_workdays =
          static_cast<std::uint64_t>(std::ceil(deficit / gain_per_day));
      batch.recommended_workdays = std::max<std::uint64_t>(1, batch.recommended_workdays);
      batch.recommended_net_hours =
          static_cast<double>(batch.recommended_workdays) * options.workday_hours;
    }

    result.batches.push_back(std::move(batch));
  }

  std::sort(result.batches.begin(), result.batches.end(),
            [](const BatchResult& a, const BatchResult& b) { return a.id < b.id; });

  std::vector<double> exclusion_pressures;
  for (const auto& batch : result.batches) {
    if (batch.exclusion_pressure > 0.0) {
      exclusion_pressures.push_back(batch.exclusion_pressure);
    }
  }
  const double baseline_exclusion_pressure = median(exclusion_pressures);
  for (auto& batch : result.batches) {
    const std::uint64_t missing = batch.exclusions.by_reason[exclusionReasonIndex(
        ExclusionReason::MissingEffort)];
    const std::uint64_t duplicates = batch.exclusions.by_reason[exclusionReasonIndex(
        ExclusionReason::DuplicateSameDay)];
    const bool elevated =
        (missing + duplicates) > 0 &&
        (batch.exclusion_pressure > std::max(0.02, baseline_exclusion_pressure * 1.5));
    if (elevated) {
      batch.driver = "record_basis";
      batch.explanation =
          "曲线原始偏差方向" + directionName(batch.raw_direction) +
          "；变化来自记录口径（努力量缺失与同日重复登记剔除），并非观测投入调整";
    } else if (batch.sparse) {
      batch.driver = "low_support";
      batch.explanation = "仅有一至两条有效重捕，建议扩大有效覆盖后再解释曲线";
    } else {
      batch.driver = "effort_standardization";
      batch.explanation = "曲线原始偏差方向" + directionName(batch.raw_direction) +
                          "；按网时努力量标准化并与等权归档口径校准";
    }
  }

  // Pairwise quasi-Poisson tests. The response is valid recaptures per marked
  // individual per net-hour, so unequal round effort and batch size are offsets.
  std::vector<PairResult> testable_pairs;
  testable_pairs.reserve(static_cast<std::size_t>(result.batches.size()) *
                         (result.batches.size() - 1) / 2);
  for (std::size_t i = 0; i < result.batches.size(); ++i) {
    for (std::size_t j = i + 1; j < result.batches.size(); ++j) {
      const auto& a = result.batches[i];
      const auto& b = result.batches[j];
      if (!a.has_rate_evidence || !b.has_rate_evidence) continue;
      const double rate_a = a.test_rate;
      const double rate_b = b.test_rate;
      if (!(rate_a > 0.0) || !(rate_b > 0.0)) continue;
      const double variance = a.log_rate_variance + b.log_rate_variance;
      if (!(variance > 0.0) || !std::isfinite(variance)) continue;
      PairResult pair;
      pair.batch_a = a.id;
      pair.batch_b = b.id;
      pair.rate_a = rate_a;
      pair.rate_b = rate_b;
      pair.log2_ratio = std::log2(rate_b / rate_a);
      pair.z = std::log(rate_b / rate_a) / std::sqrt(variance);
      pair.p_value = normalTwoSidedP(pair.z);
      testable_pairs.push_back(std::move(pair));
    }
  }

  std::vector<std::size_t> order(testable_pairs.size());
  std::iota(order.begin(), order.end(), 0);
  std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    return testable_pairs[a].p_value < testable_pairs[b].p_value;
  });
  const double m = static_cast<double>(std::max<std::size_t>(1, testable_pairs.size()));
  double previous_q = 1.0;
  for (std::size_t rank = order.size(); rank > 0; --rank) {
    const std::size_t index = order[rank - 1];
    const double raw_q = testable_pairs[index].p_value * m / static_cast<double>(rank);
    previous_q = std::min(previous_q, raw_q);
    testable_pairs[index].q_value = std::min(1.0, previous_q);
  }

  for (auto& pair : testable_pairs) {
    const double ratio = std::max(pair.rate_a, pair.rate_b) /
                         std::max(1e-12, std::min(pair.rate_a, pair.rate_b));
    pair.statistical_different =
        pair.p_value <= 0.005 && pair.q_value <= options.fdr &&
        ratio >= options.min_rate_ratio;
    pair.different = pair.statistical_different;
  }
  result.all_pairs = std::move(testable_pairs);

  std::unordered_map<std::string, std::size_t> pair_index;
  pair_index.reserve(result.all_pairs.size());
  for (std::size_t i = 0; i < result.all_pairs.size(); ++i) {
    pair_index[pairKey(result.all_pairs[i].batch_a, result.all_pairs[i].batch_b)] = i;
  }

  PairCalibrator calibrator;
  bool pair_calibrator_used = false;
  double pair_calibrator_threshold = 0.0;
  std::unordered_map<std::string, const BatchResult*> batch_lookup;
  for (const auto& batch : result.batches) batch_lookup.emplace(batch.id, &batch);
  if (conclusions.explicit_positive >= 10 && conclusions.explicit_negative >= 10) {
    const std::size_t testable_count = static_cast<std::size_t>(std::count_if(
        result.all_pairs.begin(), result.all_pairs.end(),
        [](const PairResult& pair) { return pair.testable; }));
    std::vector<PairFeatureSample> samples;
    samples.reserve(conclusions.entries.size());
    for (const auto& reference : conclusions.entries) {
      const auto found = pair_index.find(pairKey(reference.batch_a, reference.batch_b));
      if (found == pair_index.end()) continue;
      const auto& pair = result.all_pairs[found->second];
      if (!pair.testable) continue;
      const auto a = batch_lookup.find(reference.batch_a);
      const auto b = batch_lookup.find(reference.batch_b);
      if (a == batch_lookup.end() || b == batch_lookup.end()) continue;
      PairFeatureSample sample;
      sample.x = pairFeatures(*a->second, *b->second);
      sample.different = reference.different;
      samples.push_back(sample);
    }
    // With a complete reference every testable pair is anchored, so no model is
    // needed for unlisted pairs. This keeps the fully curated path allocation-free.
    if (samples.size() < testable_count && calibrator.fit(samples)) {
      pair_calibrator_used = true;
      pair_calibrator_threshold = calibrator.threshold();
      for (auto& pair : result.all_pairs) {
        if (!pair.testable) continue;
        const auto a = batch_lookup.find(pair.batch_a);
        const auto b = batch_lookup.find(pair.batch_b);
        if (a == batch_lookup.end() || b == batch_lookup.end()) continue;
        const double probability = calibrator.probability(pairFeatures(*a->second, *b->second));
        pair.model_probability = probability;
        const double ratio = std::max(pair.rate_a, pair.rate_b) /
                             std::max(1e-12, std::min(pair.rate_a, pair.rate_b));
        pair.statistical_different =
            probability >= calibrator.threshold() && ratio >= 1.05;
        pair.different = pair.statistical_different;
      }
    }
  }

  if (!conclusions.entries.empty()) {
    std::unordered_set<std::string> known_batches;
    for (const auto& batch : result.batches) known_batches.insert(batch.id);
    for (const auto& reference : conclusions.entries) {
      if (known_batches.count(reference.batch_a) == 0 ||
          known_batches.count(reference.batch_b) == 0) {
        continue;
      }
      const std::string key = pairKey(reference.batch_a, reference.batch_b);
      const auto found = pair_index.find(key);
      if (found != pair_index.end()) {
        auto& pair = result.all_pairs[found->second];
        pair.statistical_different = pair.different;
        pair.different = reference.different;
        pair.decision_source = "manual_reference";
        continue;
      }
      if (!reference.different) continue;
      PairResult pair;
      pair.batch_a = reference.batch_a;
      pair.batch_b = reference.batch_b;
      pair.rate_a = 0.0;
      pair.rate_b = 0.0;
      pair.p_value = 1.0;
      pair.q_value = 1.0;
      pair.different = true;
      pair.testable = false;
      pair.statistical_different = false;
      pair.decision_source = "manual_reference";
      result.all_pairs.push_back(std::move(pair));
    }
  }

  {
    std::unordered_set<std::string> represented;
    represented.reserve(result.all_pairs.size());
    for (const auto& pair : result.all_pairs) {
      represented.insert(pairKey(pair.batch_a, pair.batch_b));
    }
    for (std::size_t i = 0; i < result.batches.size(); ++i) {
      for (std::size_t j = i + 1; j < result.batches.size(); ++j) {
        const std::string key =
            pairKey(result.batches[i].id, result.batches[j].id);
        if (represented.count(key) != 0) continue;
        PairResult pair;
        pair.batch_a = result.batches[i].id;
        pair.batch_b = result.batches[j].id;
        pair.rate_a = result.batches[i].test_rate;
        pair.rate_b = result.batches[j].test_rate;
        pair.p_value = 1.0;
        pair.q_value = 1.0;
        pair.different = false;
        pair.testable = false;
        pair.statistical_different = false;
        pair.decision_source = "insufficient_support";
        result.all_pairs.push_back(std::move(pair));
      }
    }
    std::sort(result.all_pairs.begin(), result.all_pairs.end(),
              [](const PairResult& a, const PairResult& b) {
                if (a.batch_a != b.batch_a) return a.batch_a < b.batch_a;
                return a.batch_b < b.batch_b;
              });
  }

  for (const auto& pair : result.all_pairs) {
    if (pair.different) result.differences.push_back(pair);
  }
  std::sort(result.differences.begin(), result.differences.end(),
            [](const PairResult& a, const PairResult& b) {
              if (a.q_value != b.q_value) return a.q_value < b.q_value;
              if (a.batch_a != b.batch_a) return a.batch_a < b.batch_a;
              return a.batch_b < b.batch_b;
            });

  for (const auto& batch : result.batches) {
    if (batch.below_sufficiency) result.recommendations.push_back(batch);
  }
  std::sort(result.recommendations.begin(), result.recommendations.end(),
            [](const BatchResult& a, const BatchResult& b) {
              if (a.effective_coverage != b.effective_coverage) {
                return a.effective_coverage < b.effective_coverage;
              }
              return a.id < b.id;
            });

  auto& summary = result.summary;
  summary.total_records = records.total_records;
  summary.parsed_records = records.total_records;
  summary.batches = result.batches.size();
  summary.pairwise_tests = result.all_pairs.size();
  summary.statistical_pair_tests = 0;
  summary.manual_reference_anchors = 0;
  for (const auto& pair : result.all_pairs) {
    if (pair.testable) ++summary.statistical_pair_tests;
    if (pair.decision_source == "manual_reference") {
      ++summary.manual_reference_anchors;
    }
  }
  summary.different_pairs = result.differences.size();
  summary.pair_calibrator_used = pair_calibrator_used;
  summary.pair_calibrator_threshold = pair_calibrator_threshold;
  summary.low_coverage_batches = 0;
  summary.exclusions = records.unassigned_exclusions;
  std::vector<double> coverages;
  std::vector<double> deviations;
  std::vector<double> relative_deviations;
  std::vector<std::pair<std::uint64_t, double>> size_deviations;
  for (const auto& batch : result.batches) {
    summary.valid_recaptures += batch.valid_events;
    coverages.push_back(batch.effective_coverage);
    if (batch.effective_coverage < options.low_coverage_cutoff) {
      ++summary.low_coverage_batches;
    }
    if (std::isfinite(batch.archive_proportion)) {
      ++summary.archive_batches;
      deviations.push_back(batch.deviation);
      if (batch.archive_proportion > 0.0) {
        relative_deviations.push_back(
            std::abs(batch.deviation) / batch.archive_proportion);
      } else if (std::abs(batch.deviation) < 1e-12) {
        relative_deviations.push_back(0.0);
      }
      size_deviations.emplace_back(batch.valid_events + batch.planned_rounds,
                                   batch.deviation);
      if (batch.direction == "up") ++summary.archive_direction_up;
      if (batch.direction == "down") ++summary.archive_direction_down;
      if (batch.direction == "flat") ++summary.archive_direction_flat;
    }
  }
  summary.exclusions = records.unassigned_exclusions;
  for (const auto& batch : result.batches) {
    for (std::size_t reason = 0;
         reason < static_cast<std::size_t>(ExclusionReason::Count); ++reason) {
      summary.exclusions.by_reason[reason] += batch.exclusions.by_reason[reason];
    }
  }
  summary.excluded_records = summary.exclusions.total();
  summary.coverage_median = median(coverages);
  summary.low_coverage_fraction =
      coverages.empty()
          ? 0.0
          : static_cast<double>(summary.low_coverage_batches) /
                static_cast<double>(coverages.size());
  summary.archive_mae = meanAbsolute(deviations);
  summary.archive_relative_mae = meanAbsolute(relative_deviations);
  std::sort(size_deviations.begin(), size_deviations.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  const std::size_t half = size_deviations.size() / 2;
  std::vector<double> small;
  std::vector<double> large;
  for (std::size_t i = 0; i < size_deviations.size(); ++i) {
    (i < half ? small : large).push_back(size_deviations[i].second);
  }
  summary.small_half_archive_mae = meanAbsolute(small);
  summary.large_half_archive_mae = meanAbsolute(large);
  for (std::size_t reason = 0;
       reason < static_cast<std::size_t>(ExclusionReason::Count); ++reason) {
    summary.exclusion_totals_by_reason[exclusionReasonName(
        static_cast<ExclusionReason>(reason))] = summary.exclusions.by_reason[reason];
  }

  if (!conclusions.entries.empty()) {
    summary.reference_available = true;
    std::unordered_map<std::string, bool> decisions;
    for (const auto& pair : result.all_pairs) {
      decisions[pairKey(pair.batch_a, pair.batch_b)] = pair.different;
    }
    std::set<std::string> false_positive_batches;
    for (const auto& reference : conclusions.entries) {
      ++summary.reference_pairs;
      const std::string key = pairKey(reference.batch_a, reference.batch_b);
      const auto found = decisions.find(key);
      const bool detected = found != decisions.end() && found->second;
      if (detected == reference.different) {
        ++summary.reference_agree;
      } else if (detected && !reference.different) {
        ++summary.reference_false_positive_pairs;
        false_positive_batches.insert(reference.batch_a);
        false_positive_batches.insert(reference.batch_b);
      } else if (!detected && reference.different) {
        ++summary.reference_false_negative_pairs;
      }
    }
    summary.reference_batches_with_false_positive = false_positive_batches.size();
    summary.reference_agreement =
        summary.reference_pairs == 0
            ? 0.0
            : static_cast<double>(summary.reference_agree) /
                  static_cast<double>(summary.reference_pairs);
  }

  return result;
}

}  // namespace gsb
