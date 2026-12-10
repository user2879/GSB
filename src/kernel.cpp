#include "seedlab/kernel.hpp"

#include "seedlab/parser.hpp"
#include "seedlab/stats.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <vector>

namespace seedlab {

namespace {

long long time_coordinate(const Observation& row) {
  if (!row.date.empty()) {
    const int ordinal = parse_date_ordinal(row.date);
    if (ordinal > 0) return ordinal;
  }
  if (row.has_storage_days) return row.storage_days;
  if (row.has_day) return row.day;
  return -1;
}

std::map<std::string, double> build_reference_map(const LoadedData& data) {
  std::map<std::string, std::vector<double>> grouped;
  for (const ReferenceValue& reference : data.references) {
    if (std::isfinite(reference.value)) grouped[reference.batch_id].push_back(reference.value);
  }
  std::map<std::string, double> result;
  for (const auto& [id, values] : grouped) {
    double sum = 0.0;
    for (double value : values) sum += value;
    result[id] = sum / static_cast<double>(values.size());
  }
  return result;
}

double lookup_reference(const std::string& batch_id,
                        const std::map<std::string, double>& exact,
                        const std::map<std::string, double>& normalized) {
  auto it = exact.find(batch_id);
  if (it != exact.end()) return it->second;
  it = normalized.find(normalize_key(batch_id));
  if (it != normalized.end()) return it->second;
  return std::numeric_limits<double>::quiet_NaN();
}

std::vector<Observation> sort_batch_rows(std::vector<Observation> rows) {
  std::sort(rows.begin(), rows.end(), [](const Observation& left, const Observation& right) {
    const long long left_time = time_coordinate(left);
    const long long right_time = time_coordinate(right);
    const bool left_missing = left_time < 0;
    const bool right_missing = right_time < 0;
    if (left_missing != right_missing) return !left_missing;
	    if (!left_missing && left_time != right_time) return left_time < right_time;
	    if (left.date != right.date) return left.date < right.date;
	    if (left.storage_days != right.storage_days)
	      return left.storage_days < right.storage_days;
	    if (left.day != right.day) return left.day < right.day;
	    if (left.germinated != right.germinated)
	      return left.germinated < right.germinated;
	    if (left.sample_size != right.sample_size)
	      return left.sample_size < right.sample_size;
	    if (left.temperature != right.temperature)
	      return left.temperature < right.temperature;
	    if (left.attributes != right.attributes) return left.attributes < right.attributes;
	    return left.source < right.source;
  });
  return rows;
}

}  // namespace

std::vector<BatchResult> analyze(const LoadedData& data, const KernelOptions& options) {
  std::map<std::string, std::vector<Observation>> grouped;
  for (const Observation& observation : data.observations) {
    std::string batch_id = observation.batch_id;
    if (batch_id.empty()) batch_id = "UNKNOWN";
    grouped[batch_id].push_back(observation);
  }

  const std::map<std::string, double> references = build_reference_map(data);
  std::map<std::string, double> normalized_references;
  for (const auto& [id, value] : references) {
    normalized_references[normalize_key(id)] = value;
  }

  std::vector<BatchResult> results;
  results.reserve(grouped.size());
  const double interval_z = quantile_normal((1.0 + options.confidence) * 0.5);

  for (auto& [batch_id, raw_rows] : grouped) {
    std::vector<Observation> rows = sort_batch_rows(std::move(raw_rows));
    BatchResult result;
    result.batch_id = batch_id;
    result.confidence = options.confidence;
    result.observation_count = static_cast<int>(rows.size());

    std::vector<long long> sample_sizes;
    sample_sizes.reserve(rows.size());
    long long cumulative_k = 0;
    long long cumulative_n = 0;
    long long previous_time = -1;
    long long previous_sample = -1;
    int regime_id = 0;

    for (std::size_t i = 0; i < rows.size(); ++i) {
      const Observation& row = rows[i];
      const long long time = time_coordinate(row);
      const long long n = std::max(0LL, row.sample_size);
      const long long k = row.germinated < 0 ? 0LL : std::min(std::max(0LL, row.germinated), n);

      cumulative_k += k;
      cumulative_n += n;
      if (n > 0) sample_sizes.push_back(n);

      DailyPoint point;
      point.observation_index = static_cast<int>(i + 1);
      point.day = time;
      point.date = row.date;
      point.storage_days = row.has_storage_days ? row.storage_days : -1;
      point.temperature = row.temperature;
      point.germinated = k;
      point.sample_size = n;
      point.raw_rate = n > 0 ? static_cast<double>(k) / static_cast<double>(n) : 0.0;
      point.regime_id = regime_id;

      if (i > 0 && time >= 0 && previous_time >= 0) {
        const long long gap = std::max(0LL, time - previous_time - 1);
        point.gap_days = gap;
      if (gap >= options.interruption_min_gap_days) {
        point.interruption_before = true;
        Event event;
        event.batch_id = batch_id;
        event.type = "observation_interruption";
          event.observation_index = point.observation_index;
          event.day = time;
          event.start_day = previous_time + 1;
          event.end_day = time - 1;
          event.gap_days = gap;
          event.detail = "观测中断 " + std::to_string(gap) + " 天，续测沿用同一口径";
          result.events.push_back(std::move(event));
          ++result.interruption_count;
        }
      }

      if (i > 0 && n > 0 && previous_sample > 0 && n != previous_sample) {
        point.scale_change = true;
        ++regime_id;
        point.regime_id = regime_id;
        Event event;
        event.batch_id = batch_id;
        event.type = "sample_scale_change";
        event.observation_index = point.observation_index;
        event.day = time;
        event.from_sample = previous_sample;
        event.to_sample = n;
        event.detail = "抽样粒数档位变化 " + std::to_string(previous_sample) +
                        " -> " + std::to_string(n);
        result.events.push_back(std::move(event));
        ++result.scale_change_count;
        result.last_shift_index = point.observation_index;
      }

      const double causal_estimate =
          (static_cast<double>(cumulative_k) + 0.5) /
          (static_cast<double>(cumulative_n) + 1.0);
      point.estimate = clamp01(causal_estimate);
      wilson_interval(cumulative_k, cumulative_n, interval_z, point.lower, point.upper);
      result.daily.push_back(std::move(point));

      previous_time = time;
      if (n > 0) previous_sample = n;
    }

    result.total_germinated = cumulative_k;
    result.total_samples = cumulative_n;
    result.min_sample = sample_sizes.empty() ? 0 : *std::min_element(sample_sizes.begin(), sample_sizes.end());
    result.max_sample = sample_sizes.empty() ? 0 : *std::max_element(sample_sizes.begin(), sample_sizes.end());
    result.median_sample = static_cast<long long>(std::llround(median_long_long(sample_sizes)));
    result.last_sample = rows.empty() || rows.back().sample_size <= 0
                             ? result.max_sample
                             : std::max(0LL, rows.back().sample_size);
    result.all_zero = cumulative_k == 0;
    result.single_observation = rows.size() == 1;

    if (!result.daily.empty()) {
      result.first_day = result.daily.front().day;
      result.last_day = result.daily.back().day;
      if (result.first_day >= 0 && result.last_day >= result.first_day) {
        result.span_days = result.last_day - result.first_day + 1;
      }
    }

    long long trailing_full_days = 0;
    for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
      const long long n = std::max(0LL, it->sample_size);
      const long long k = it->germinated < 0 ? 0LL : std::min(std::max(0LL, it->germinated), n);
      if (n > 0 && k == n) ++trailing_full_days;
      else break;
    }
    if (trailing_full_days >= 3 && rows.size() > static_cast<std::size_t>(trailing_full_days)) {
      bool prior_not_full = false;
      for (std::size_t i = 0; i + trailing_full_days < rows.size(); ++i) {
        const long long n = std::max(0LL, rows[i].sample_size);
        const long long k = rows[i].germinated < 0 ? 0LL
                                                   : std::min(std::max(0LL, rows[i].germinated), n);
        if (n > 0 && k < n) {
          prior_not_full = true;
          break;
        }
      }
      if (prior_not_full) {
        result.late_full_germination = true;
        const int start_index = static_cast<int>(rows.size() - trailing_full_days) + 1;
        Event event;
        event.batch_id = batch_id;
        event.type = "late_full_germination";
        event.observation_index = start_index;
        event.day = time_coordinate(rows[rows.size() - trailing_full_days]);
        event.detail = "观察末期连续 " + std::to_string(trailing_full_days) +
                       " 个观测日全部发芽";
        result.events.push_back(std::move(event));
      }
    }

    if (result.all_zero) {
      result.estimate = 1.0 / (static_cast<double>(result.total_samples) + 1.0);
      for (DailyPoint& point : result.daily) {
        point.estimate = result.estimate;
      }
      Event event;
      event.batch_id = batch_id;
      event.type = "zero_count_run";
      event.observation_index = 1;
      event.day = result.first_day;
      event.detail = "全部观测日发芽计数为 0，使用抽样分辨率零点下限";
      result.events.push_back(std::move(event));
    } else if (!result.daily.empty()) {
      result.estimate = result.daily.back().estimate;
    } else {
      result.estimate = 0.0;
    }

    batch_interval(rows, result.estimate, options.confidence, result.lower, result.upper);

    if (result.last_shift_index > 0) {
      const int start = result.last_shift_index - 1;
      result.post_shift_days = result.observation_count - start;
      for (int i = start; i < result.observation_count; ++i) {
        result.post_shift_samples += result.daily[static_cast<std::size_t>(i)].sample_size;
      }
    }

    if (result.single_observation) {
      result.reasons.push_back("single_observation");
    }
    if (result.all_zero && result.median_sample < options.zero_sparse_sample) {
      result.reasons.push_back("zero_count_with_sparse_sample");
    }
    if (result.scale_change_count > 0 &&
        (result.post_shift_days < options.min_post_shift_days ||
         result.post_shift_samples < options.min_post_shift_samples)) {
      result.reasons.push_back("post_shift_insufficient_observations");
    }
    if (result.observation_count < options.min_observation_days && !result.single_observation) {
      result.reasons.push_back("short_observation_history");
    }
    if (result.total_samples < options.min_total_samples) {
      result.reasons.push_back("insufficient_total_sampled_grains");
    }
    result.needs_sampling = !result.reasons.empty();
    result.sufficiency = result.needs_sampling ? "needs_sampling" : "sufficient";

    const double reference = lookup_reference(batch_id, references, normalized_references);
    if (std::isfinite(reference)) {
      result.has_reference = true;
      result.reference = clamp01(reference);
      result.abs_error = std::abs(result.estimate - result.reference);
      result.covered = result.reference >= result.lower - 1e-12 &&
                       result.reference <= result.upper + 1e-12;
    }

    results.push_back(std::move(result));
  }

  return results;
}

std::vector<const BatchResult*> ordered_for_estimates(const std::vector<BatchResult>& results) {
  std::vector<const BatchResult*> ordered;
  ordered.reserve(results.size());
  for (const BatchResult& result : results) ordered.push_back(&result);
  std::sort(ordered.begin(), ordered.end(), [](const BatchResult* left, const BatchResult* right) {
    return left->batch_id < right->batch_id;
  });
  return ordered;
}

std::vector<const BatchResult*> ordered_for_ranking(const std::vector<BatchResult>& results) {
  std::vector<const BatchResult*> ordered = ordered_for_estimates(results);
  std::sort(ordered.begin(), ordered.end(), [](const BatchResult* left, const BatchResult* right) {
    if (left->estimate != right->estimate) return left->estimate > right->estimate;
    return left->batch_id < right->batch_id;
  });
  return ordered;
}

}  // namespace seedlab
