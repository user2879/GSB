#include "rsdiag/stats.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace rsdiag {
namespace {

constexpr double kEpsilon = 1e-15;

double clamp_probability(double probability) {
  return std::clamp(probability, 1e-15, 1.0 - 1e-15);
}

double beta_continued_fraction(double a, double b, double x) {
  constexpr int kMaxIterations = 500;
  constexpr double kTiny = 1e-300;
  constexpr double kTolerance = 3e-14;

  const double qab = a + b;
  const double qap = a + 1.0;
  const double qam = a - 1.0;
  double c = 1.0;
  double d = 1.0 - qab * x / qap;
  if (std::abs(d) < kTiny) d = kTiny;
  d = 1.0 / d;
  double h = d;

  for (int m = 1; m <= kMaxIterations; ++m) {
    const int m2 = 2 * m;
    double aa = m * (b - m) * x / ((qam + m2) * (a + m2));
    d = 1.0 + aa * d;
    if (std::abs(d) < kTiny) d = kTiny;
    c = 1.0 + aa / c;
    if (std::abs(c) < kTiny) c = kTiny;
    d = 1.0 / d;
    h *= d * c;

    aa = -(a + m) * (qab + m) * x / ((a + m2) * (qap + m2));
    d = 1.0 + aa * d;
    if (std::abs(d) < kTiny) d = kTiny;
    c = 1.0 + aa / c;
    if (std::abs(c) < kTiny) c = kTiny;
    d = 1.0 / d;
    const double delta = d * c;
    h *= delta;
    if (std::abs(delta - 1.0) <= kTolerance) break;
  }
  return h;
}

double regularized_incomplete_beta(double a, double b, double x) {
  if (x <= 0.0) return 0.0;
  if (x >= 1.0) return 1.0;
  const double log_term = std::lgamma(a + b) - std::lgamma(a) - std::lgamma(b) +
                          a * std::log(x) + b * std::log1p(-x);
  const double front = std::exp(log_term);
  if (x < (a + 1.0) / (a + b + 2.0)) {
    return front * beta_continued_fraction(a, b, x) / a;
  }
  return 1.0 - front * beta_continued_fraction(b, a, 1.0 - x) / b;
}

}  // namespace

void RunningStats::add(double value) {
  if (!std::isfinite(value)) {
    ++non_finite_count_;
    return;
  }
  ++count_;
  if (count_ == 1) {
    mean_ = value;
    m2_ = 0.0;
    min_ = value;
    max_ = value;
    return;
  }
  min_ = std::min(min_, value);
  max_ = std::max(max_, value);
  const double delta = value - mean_;
  mean_ += delta / static_cast<double>(count_);
  const double delta2 = value - mean_;
  m2_ += delta * delta2;
}

void RunningStats::add_repeated(double value, std::uint64_t count) {
  if (!std::isfinite(value)) {
    non_finite_count_ += count;
    return;
  }
  if (count == 0) return;
  if (count_ == 0) {
    count_ = count;
    mean_ = value;
    m2_ = 0.0;
    min_ = value;
    max_ = value;
    return;
  }

  const std::uint64_t old_count = count_;
  const std::uint64_t new_count = count_ + count;
  const double weight = static_cast<double>(count);
  const double delta = value - mean_;
  const double new_mean = mean_ + delta * weight / static_cast<double>(new_count);
  m2_ += delta * delta * static_cast<double>(old_count) * weight /
         static_cast<double>(new_count);
  mean_ = new_mean;
  count_ = new_count;
  min_ = std::min(min_, value);
  max_ = std::max(max_, value);
}

void RunningStats::merge(const RunningStats& other) {
  if (other.count_ == 0) {
    non_finite_count_ += other.non_finite_count_;
    return;
  }
  if (count_ == 0) {
    *this = other;
    return;
  }
  const std::uint64_t new_count = count_ + other.count_;
  const double delta = other.mean_ - mean_;
  const double weight_b = static_cast<double>(other.count_) / static_cast<double>(new_count);
  m2_ += other.m2_ + delta * delta * static_cast<double>(count_) * weight_b;
  mean_ += delta * weight_b;
  count_ = new_count;
  min_ = std::min(min_, other.min_);
  max_ = std::max(max_, other.max_);
  non_finite_count_ += other.non_finite_count_;
}

double RunningStats::mean() const { return count_ == 0 ? 0.0 : mean_; }

double RunningStats::variance() const {
  if (count_ < 2) return 0.0;
  return std::max(0.0, m2_ / static_cast<double>(count_ - 1));
}

double RunningStats::standard_deviation() const { return std::sqrt(variance()); }

double RunningStats::sum() const { return mean_ * static_cast<double>(count_); }

double RunningStats::sum_of_squares() const {
  if (count_ == 0) return 0.0;
  return m2_ + static_cast<double>(count_) * mean_ * mean_;
}

double normal_quantile(double probability) {
  probability = clamp_probability(probability);
  // Peter J. Acklam's rational approximation, with one Newton refinement.
  static constexpr double a[] = {
      -3.969683028665376e+01, 2.209460984245205e+02, -2.759285104469687e+02,
      1.383577518672690e+02,  -3.066479806614716e+01, 2.506628277459239e+00};
  static constexpr double b[] = {
      -5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02,
      6.680131188771972e+01,  -1.328068155288572e+01};
  static constexpr double c[] = {
      -7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00,
      -2.549732539343734e+00, 4.374664141464968e+00,  2.938163982698783e+00};
  static constexpr double d[] = {
      7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00,
      3.754408661907416e+00};
  const double p_low = 0.02425;
  double x = 0.0;
  if (probability < p_low) {
    const double q = std::sqrt(-2.0 * std::log(probability));
    x = (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
        ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
  } else if (probability <= 1.0 - p_low) {
    const double q = probability - 0.5;
    const double r = q * q;
    x = (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
        (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
  } else {
    const double q = std::sqrt(-2.0 * std::log(1.0 - probability));
    x = -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
        ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
  }
  return x;
}

double student_t_cdf(double t, double degrees_of_freedom) {
  if (!std::isfinite(t)) {
    if (std::isnan(t)) return std::numeric_limits<double>::quiet_NaN();
    return t > 0.0 ? 1.0 : 0.0;
  }
  if (degrees_of_freedom <= 0.0) {
    throw std::invalid_argument("degrees_of_freedom must be positive");
  }
  if (t == 0.0) return 0.5;
  const double x = degrees_of_freedom /
                   (degrees_of_freedom + t * t);
  const double ib = regularized_incomplete_beta(0.5 * degrees_of_freedom, 0.5, x);
  return t > 0.0 ? 1.0 - 0.5 * ib : 0.5 * ib;
}

double student_t_quantile(double probability, double degrees_of_freedom) {
  probability = clamp_probability(probability);
  if (degrees_of_freedom <= 0.0) {
    throw std::invalid_argument("degrees_of_freedom must be positive");
  }
  if (probability == 0.5) return 0.0;
  if (degrees_of_freedom > 1e7) {
    // The difference is far below the reported tolerance at this point.
    return normal_quantile(probability);
  }

  double low = 0.0;
  double high = 1.0;
  while (student_t_cdf(high, degrees_of_freedom) < probability && high < 1e12) {
    high *= 2.0;
  }
  for (int iteration = 0; iteration < 180; ++iteration) {
    const double mid = 0.5 * (low + high);
    if (student_t_cdf(mid, degrees_of_freedom) < probability) {
      low = mid;
    } else {
      high = mid;
    }
    if (high - low <= std::max(1.0, std::abs(high)) * 1e-14) break;
  }
  return 0.5 * (low + high);
}

Summary summarize(const RunningStats& stats, double confidence_level,
                  std::optional<double> domain_min,
                  std::optional<double> domain_max) {
  Summary summary;
  summary.n = stats.count();
  if (summary.n == 0) return summary;

  summary.center = stats.mean();
  summary.standard_deviation = stats.standard_deviation();
  if (summary.n == 1) {
    summary.standard_error = 0.0;
    summary.critical_value = 0.0;
    summary.interval.low = summary.center;
    summary.interval.high = summary.center;
    summary.has_interval = true;
    summary.point_interval = true;
    return summary;
  }

  summary.standard_error = summary.standard_deviation /
                           std::sqrt(static_cast<double>(summary.n));
  summary.critical_value = student_t_quantile(
      0.5 + 0.5 * std::clamp(confidence_level, 0.0, 1.0),
      static_cast<double>(summary.n - 1));
  const double margin = summary.critical_value * summary.standard_error;
  double low = summary.center - margin;
  double high = summary.center + margin;

  if (domain_min && low < *domain_min) {
    low = *domain_min;
    summary.interval.low_clamped = true;
  }
  if (domain_max && high > *domain_max) {
    high = *domain_max;
    summary.interval.high_clamped = true;
  }
  if (domain_min && domain_max && *domain_min > *domain_max) {
    throw std::invalid_argument("domain_min must not exceed domain_max");
  }
  summary.interval.low = low;
  summary.interval.high = high;
  summary.has_interval = true;
  summary.point_interval = (high == low);
  return summary;
}

Summary summarize(const std::vector<double>& values, double confidence_level,
                  std::optional<double> domain_min,
                  std::optional<double> domain_max) {
  RunningStats stats;
  for (const double value : values) stats.add(value);
  return summarize(stats, confidence_level, domain_min, domain_max);
}

}  // namespace rsdiag
