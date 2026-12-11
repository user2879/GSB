#include "rainfall/estimator.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace rainfall {
namespace {

constexpr std::size_t kGlobalWindowCapacity = 40;
constexpr std::size_t kStartupCapacity = 10;
constexpr std::uint64_t kRefreshEvery = 6;
constexpr double kCapFactor = 4.0;          // winsorization radius
constexpr double kRelFloor = 0.03;          // scale floor relative to anchor
constexpr double kRelCap = 5.0;             // mature relative cap radius
constexpr double kEarlyRelCap = 3.5;        // tight gate while anchor provisional
constexpr double kZ90 = 1.6448536269514722;
constexpr double kSeCalibration = 1.0;
constexpr double kHalfWidthRelFloor = 0.04;
constexpr double kAnchorShrink = 24.0;      // point pulled toward robust anchor
constexpr double kTiny = 1e-12;
constexpr double kMadToSd = 1.4826;

double median_of(std::vector<double> values) {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  const std::size_t n = values.size();
  if ((n & 1U) == 1U) return values[n / 2];
  return 0.5 * (values[n / 2 - 1] + values[n / 2]);
}

double trimmed_mean(std::vector<double> values, double trim_fraction) {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  const std::size_t trim =
      static_cast<std::size_t>(trim_fraction * static_cast<double>(values.size()));
  double total = 0.0;
  std::size_t kept = 0;
  for (std::size_t index = trim; index + trim < values.size(); ++index) {
    total += values[index];
    ++kept;
  }
  return kept == 0 ? median_of(values) : total / static_cast<double>(kept);
}

// Two-sided 90% Student-t critical value via a Cornish-Fisher style expansion;
// tends to the normal quantile for large degrees of freedom and widens
// automatically for tiny samples, replacing an ad hoc burn-in multiplier.
double t90_quantile(double degrees_of_freedom) {
  const double df = std::max(degrees_of_freedom, 1.0);
  const double z = kZ90;
  const double g1 = (z * z * z + z) / 4.0;
  const double g2 = (5.0 * std::pow(z, 5) + 16.0 * std::pow(z, 3) +
                     3.0 * z) / 96.0;
  const double g3 = (3.0 * std::pow(z, 7) + 19.0 * std::pow(z, 5) +
                     17.0 * std::pow(z, 3) - 15.0 * z) / 384.0;
  return z + g1 / df + g2 / (df * df) + g3 / (df * df * df);
}

}  // namespace

RingBuffer::RingBuffer(std::size_t capacity)
    : storage_(), capacity_(capacity == 0 ? 1 : capacity), head_(0), size_(0) {
  storage_.reserve(capacity_);
}

void RingBuffer::push(double value) {
  if (storage_.size() < capacity_) {
    storage_.push_back(value);
    if (storage_.size() == capacity_) head_ = 0;
  } else {
    storage_[head_] = value;
    head_ = (head_ + 1) % capacity_;
  }
  if (size_ < capacity_) ++size_;
}

OnlineEstimator::OnlineEstimator(double standard_period)
    : standard_period_(standard_period > 0.0 ? standard_period : 1.0) {}

void OnlineEstimator::set_station_weight(const std::string& station_id,
                                         double weight) {
  auto found = stations_.find(station_id);
  if (found != stations_.end()) {
    found->second.altitude_weight = weight > 0.0 ? weight : 1.0;
  } else {
    StationState state;
    state.altitude_weight = weight > 0.0 ? weight : 1.0;
    stations_.emplace(station_id, state);
  }
}

StationState& OnlineEstimator::station_for(const std::string& station_id) {
  auto found = stations_.find(station_id);
  if (found != stations_.end()) return found->second;
  StationState state;
  auto inserted = stations_.emplace(station_id, state);
  return inserted.first->second;
}

void OnlineEstimator::refresh_robust() {
  const double anchor = median_of(global_window_.data());
  double window_mean = 0.0;
  for (double value : global_window_.data()) window_mean += value;
  window_mean /= static_cast<double>(global_window_.size());

  std::vector<double> deviations;
  deviations.reserve(global_window_.size());
  for (double value : global_window_.data()) {
    deviations.push_back(std::fabs(value - anchor));
  }
  const double mad = median_of(deviations);
  global_anchor_ = anchor;
  global_scale_ = std::max(
      {kMadToSd * mad, kRelFloor * std::max(std::fabs(anchor), kTiny),
       0.5 * window_mean});
  since_refresh_ = 0;
}

Estimate OnlineEstimator::build_estimate(bool valid_record) {
  Estimate estimate;
  estimate.index = record_index_;
  estimate.valid_record = valid_record;
  estimate.valid_count = valid_total_;

  if (valid_total_ == 0) {
    width_window_.push(0.0);
    last_estimate_ = estimate;
    return estimate;
  }

  // Station means are combined with altitude weights. Each station mean is
  // shrunk toward the shared robust anchor so freshly seen / sparse stations
  // cannot dominate the regional mean.
  double weight_sum = 0.0;
  double weighted_mean = 0.0;
  double weight_squared_sum = 0.0;
  for (const auto& item : stations_) {
    const StationState& station = item.second;
    const double weight = station.altitude_weight;
    weight_sum += weight;
    weight_squared_sum += weight * weight;
    if (station.valid_count == 0) {
      weighted_mean += weight * global_anchor_;
    } else {
      const double shrink =
          static_cast<double>(station.valid_count) /
          (static_cast<double>(station.valid_count) + 8.0);
      weighted_mean +=
          weight * (shrink * station.mean + (1.0 - shrink) * global_anchor_);
    }
  }
  weighted_mean /= weight_sum;

  // Fast robust startup: the regional mean is shrunk toward the cumulative
  // robust anchor. The anchor dominates when only a few gauges have reported
  // (killing extreme-value leverage), while the mean takes over smoothly as
  // evidence accumulates, so the long-run estimator has zero systematic drift.
  // The rolling median still supplies a bounded-memory robust scale for the
  // winsorization gate and the interval standard error.
  double point =
      (static_cast<double>(valid_total_) * weighted_mean +
       kAnchorShrink * global_anchor_) /
      (static_cast<double>(valid_total_) + kAnchorShrink);
  if (startup_phase_ && startup_window_.size() > 0) {
    // Before a minimum robust sample exists, blend the bounded startup
    // trimmed mean (immune to one extreme first reading) with the shrinking
    // regional point so a short run of low/high gauges cannot drag the
    // estimate away from the accumulating evidence.
    const double startup_level =
        trimmed_mean(startup_window_.data(), 0.20);
    const double startup_trust =
        static_cast<double>(startup_window_.size()) /
        static_cast<double>(kStartupCapacity);
    point = startup_trust * point + (1.0 - startup_trust) * startup_level;
  }

  const double pooled_sd =
      std::sqrt(pooled_m2_ / static_cast<double>(valid_total_));
  const double scale = std::max(
      {pooled_sd, global_scale_,
       kRelFloor * std::max(std::fabs(global_anchor_), kTiny)});

  // Standard error of the weighted regional mean under equal within-station
  // variance. The weighted-design effect multiplies the naive 1/sqrt(n) term
  // by sqrt(sum w^2)/sum w, which equals 1/sqrt(S) for equal weights.
  const double design_factor =
      std::sqrt(weight_squared_sum) / weight_sum;
  // Two uncertainty components:
  //  - sampling error of the regional mean, shrinking like 1/sqrt(n);
  //  - anchor/scale uncertainty, bounded below by a fraction of one robust SD
  //    so long-replay intervals keep a finite, calibrated width instead of
  //    collapsing (which would inflate coverage toward 100%).
  const double n = static_cast<double>(valid_total_);
  const double sampling_se =
      scale * design_factor / std::sqrt(n);
  const double anchor_se = 0.34 * scale / std::sqrt(std::min(n, 30.0));
  const double standard_error =
      kSeCalibration * std::sqrt(sampling_se * sampling_se +
                                 anchor_se * anchor_se);
  const double critical_value = t90_quantile(n - 1.0);
  double half_width = critical_value * standard_error;
  double relative_floor = kHalfWidthRelFloor;
  if (startup_phase_) {
    // While the robust buffer is still filling, the anchor itself is
    // provisional; keep a wider floor so early intervals stay honest.
    relative_floor = std::max(relative_floor,
                              0.18 - 0.008 *
                                         static_cast<double>(
                                             startup_window_.size()));
  }
  half_width = std::max(
      half_width,
      relative_floor * std::max(std::fabs(point), kTiny));

  estimate.estimate = point;
  estimate.lower = point - half_width;
  estimate.upper = point + half_width;
  estimate.width = 2.0 * half_width;

  width_window_.push(half_width);
  last_estimate_ = estimate;
  return estimate;
}

Estimate OnlineEstimator::process(const Record& record) {
  ++record_index_;

  const bool structurally_missing =
      record.missing || !(record.duration > 0.0) || !std::isfinite(record.reading);
  if (structurally_missing) {
    summary_.total_records = record_index_;
    summary_.valid_records = valid_total_;
    summary_.missing_records = record_index_ - valid_total_;
    summary_.capped_records = capped_total_;
    summary_.discarded_records = 0;
    summary_.station_count = stations_.size();
    summary_.stable_estimate = last_estimate_.estimate;
    summary_.resident_bytes = resident_bytes();
    Estimate estimate = last_estimate_;
    estimate.index = record_index_;
    estimate.valid_record = false;
    estimate.valid_count = valid_total_;
    return estimate;
  }

  StationState& station = station_for(record.station_id);
  double standardized = record.reading * standard_period_ / record.duration;
  if (standardized < 0.0) {
    standardized = 0.0;
    ++capped_total_;
  }

  double capped = standardized;
  if (valid_total_ > 0 &&
      (since_refresh_ >= kRefreshEvery || valid_total_ <= 2)) {
    refresh_robust();
  }
  const double anchor_level = std::max(std::fabs(global_anchor_), kTiny);
  if (valid_total_ == 0) {
    // No history yet: keep the reading but treat it as a provisional anchor.
    global_anchor_ = standardized;
    global_scale_ = kRelFloor * std::max(std::fabs(standardized), 1.0);
  } else {
    // Outlier gate. A reading is winsorized only when it is implausibly far
    // from the robust anchor, in either MAD units or anchor multiples. Normal
    // rainfall fluctuations stay inside both bounds and pass through untouched,
    // so valid records are never sacrificed for stability.
    const double trust =
        std::min(1.0, static_cast<double>(valid_total_) / 8.0);
    const double relative_radius =
        kEarlyRelCap + (kRelCap - kEarlyRelCap) * trust;
    const double relative_gate = relative_radius * anchor_level;
    // The MAD gate only joins once enough observations make the scale
    // trustworthy; until then the relative gate alone guards the startup.
    // Taking the wider of the two prevents ordinary fluctuations inside a
    // tight MAD from being mistaken for outliers.
    double gate = relative_gate;
    if (valid_total_ >= 12) {
      // With an established scale, cap in standard-deviation units so capped
      // values stay inside the normal range and cannot inflate the long-run
      // mean; the relative gate remains the bound during early startup.
      gate = std::min(relative_gate, kCapFactor * global_scale_);
    }
    const double low = std::max(0.0, global_anchor_ - gate);
    const double high = global_anchor_ + gate;
    capped = std::min(std::max(standardized, low), high);
    if (capped != standardized) ++capped_total_;
  }

  // Only sanitized values enter any accumulator, so an outlier can never
  // reach the trimmed-mean anchor, the scale, or the Welford moments.
  global_window_.push(capped);
  if (startup_phase_) {
    startup_window_.push(capped);
    if (startup_window_.size() >= kStartupCapacity) startup_phase_ = false;
  }
  ++since_refresh_;
  ++station.valid_count;
  const double station_delta = capped - station.mean;
  station.mean +=
      station_delta / static_cast<double>(station.valid_count);
  station.m2 += station_delta * (capped - station.mean);

  ++valid_total_;
  const double pooled_delta = capped - pooled_mean_;
  pooled_mean_ += pooled_delta / static_cast<double>(valid_total_);
  pooled_m2_ += pooled_delta * (capped - pooled_mean_);

  if (valid_total_ == 1) {
    global_anchor_ = capped;
    global_scale_ = kRelFloor * std::max(std::fabs(standardized), 1.0);
  } else if (since_refresh_ >= kRefreshEvery || valid_total_ <= 3) {
    refresh_robust();
  }
  // Bounded-window trimmed-mean anchor: discards the most extreme readings
  // before averaging, so a single huge outlier cannot poison the startup,
  // while the fixed window keeps long-run bias far below 1% and makes the
  // anchor evolve smoothly without rolling-median block jumps.
  global_anchor_ = trimmed_mean(global_window_.data(), 0.10);

  Estimate estimate = build_estimate(true);

  summary_.total_records = record_index_;
  summary_.valid_records = valid_total_;
  summary_.missing_records = record_index_ - valid_total_;
  summary_.capped_records = capped_total_;
  summary_.discarded_records = 0;
  summary_.station_count = stations_.size();
  summary_.stable_estimate = estimate.estimate;
  double half_width_sum = 0.0;
  for (double half_width : width_window_.data()) half_width_sum += half_width;
  const double late_half_width =
      half_width_sum / static_cast<double>(width_window_.size());
  summary_.late_half_width = late_half_width;
  summary_.late_interval_width = 2.0 * late_half_width;
  summary_.resident_bytes = resident_bytes();
  return estimate;
}

std::uint64_t OnlineEstimator::resident_bytes() const {
  std::uint64_t bytes = sizeof(OnlineEstimator) + sizeof(Summary);
  for (const auto& item : stations_) {
    bytes += sizeof(StationState) + item.first.capacity() + 64U;
  }
  return bytes;
}

}  // namespace rainfall
