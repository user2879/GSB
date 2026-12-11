#include "mycology/engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace mycology {
namespace {

constexpr char kMetricNames[][12] = {"entropy", "spread", "collision", "variance", "range"};

std::uint32_t to_ppm(long double value) noexcept {
  if (!(value > 0.0L)) {
    return 0;
  }
  if (value >= 1.0L) {
    return 1000000u;
  }
  const long double scaled = value * 1000000.0L + 0.5L;
  if (scaled >= 1000000.0L) {
    return 1000000u;
  }
  return static_cast<std::uint32_t>(scaled);
}

}  // namespace

const char* metric_name(Metric metric) noexcept {
  const auto index = static_cast<std::size_t>(metric);
  if (index < sizeof(kMetricNames) / sizeof(kMetricNames[0])) {
    return kMetricNames[index];
  }
  return "unknown";
}

bool parse_metric(std::string_view name, Metric& out) noexcept {
  for (std::size_t i = 0; i < sizeof(kMetricNames) / sizeof(kMetricNames[0]); ++i) {
    if (name == kMetricNames[i]) {
      out = static_cast<Metric>(i);
      return true;
    }
  }
  return false;
}

const char* invalid_reason_name(InvalidReason reason) noexcept {
  switch (reason) {
    case InvalidReason::None:
      return "none";
    case InvalidReason::InvalidDimensions:
      return "invalid_dimensions";
    case InvalidReason::SizeOverflow:
      return "size_overflow";
    case InvalidReason::LengthMismatch:
      return "length_mismatch";
    case InvalidReason::NoEffectivePixels:
      return "no_effective_pixels";
    case InvalidReason::InsufficientSamples:
      return "insufficient_samples";
    case InvalidReason::RegionOutOfRange:
      return "region_out_of_range";
  }
  return "unknown";
}

std::uint64_t Histogram::total() const noexcept {
  std::uint64_t sum = 0;
  for (const std::uint64_t count : counts) {
    sum += count;
  }
  return sum;
}

std::uint64_t Histogram::maximum() const noexcept {
  std::uint64_t maximum = 0;
  for (const std::uint64_t count : counts) {
    maximum = std::max(maximum, count);
  }
  return maximum;
}

void Histogram::clear() noexcept {
  counts.fill(0);
}

AnomalyScore score_histogram(const Histogram& histogram, Metric metric) noexcept {
  const std::uint64_t total = histogram.total();
  if (total == 0) {
    return {};
  }

  long double value = 0.0L;
  switch (metric) {
    case Metric::Entropy: {
      const long double n = static_cast<long double>(total);
      long double entropy = 0.0L;
      for (const std::uint64_t count : histogram.counts) {
        if (count == 0) {
          continue;
        }
        const long double p = static_cast<long double>(count) / n;
        entropy -= p * std::log2(p);
      }
      value = entropy / 8.0L;
      break;
    }
    case Metric::Spread: {
      const std::uint64_t peak = histogram.maximum();
      value = 1.0L - static_cast<long double>(peak) / static_cast<long double>(total);
      break;
    }
    case Metric::Collision: {
      const long double n = static_cast<long double>(total);
      long double collision = 0.0L;
      for (const std::uint64_t count : histogram.counts) {
        const long double p = static_cast<long double>(count) / n;
        collision += p * p;
      }
      value = 1.0L - collision;
      break;
    }
    case Metric::Variance: {
      const long double n = static_cast<long double>(total);
      long double weighted = 0.0L;
      for (std::size_t gray = 0; gray < kGrayLevels; ++gray) {
        weighted += static_cast<long double>(gray) *
                    static_cast<long double>(histogram.counts[gray]);
      }
      const long double mean = weighted / n;
      long double second = 0.0L;
      for (std::size_t gray = 0; gray < kGrayLevels; ++gray) {
        if (histogram.counts[gray] == 0) {
          continue;
        }
        const long double delta = static_cast<long double>(gray) - mean;
        second += delta * delta * static_cast<long double>(histogram.counts[gray]);
      }
      value = (second / n) / 16384.0L;
      break;
    }
    case Metric::GrayRange: {
      std::size_t low = kGrayLevels;
      std::size_t high = 0;
      for (std::size_t gray = 0; gray < kGrayLevels; ++gray) {
        if (histogram.counts[gray] != 0) {
          if (low == kGrayLevels) {
            low = gray;
          }
          high = gray;
        }
      }
      value = low == kGrayLevels ? 0.0L
                                 : static_cast<long double>(high - low) / 255.0L;
      break;
    }
  }

  if (!(value > 0.0L)) {
    value = 0.0L;
  } else if (value > 1.0L) {
    value = 1.0L;
  }

  AnomalyScore score;
  score.value = static_cast<double>(value);
  score.ppm = to_ppm(value);
  return score;
}

std::string format_anomaly(double value) {
  char buffer[64];
  if (!(value > 0.0)) {
    value = 0.0;
  } else if (value > 1.0) {
    value = 1.0;
  }
  std::snprintf(buffer, sizeof(buffer), "%.9f", value);
  return buffer;
}

}  // namespace mycology
