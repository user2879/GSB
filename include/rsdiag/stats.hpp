#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace rsdiag {

class RunningStats {
 public:
  void add(double value);
  void add_repeated(double value, std::uint64_t count);
  void merge(const RunningStats& other);

  std::uint64_t count() const { return count_; }
  double mean() const;
  double variance() const;
  double standard_deviation() const;
  double min() const { return min_; }
  double max() const { return max_; }
  double sum() const;
  double sum_of_squares() const;
  double range() const { return count_ == 0 ? 0.0 : max_ - min_; }
  bool finite() const { return non_finite_count_ == 0; }
  std::uint64_t non_finite_count() const { return non_finite_count_; }

 private:
  std::uint64_t count_ = 0;
  std::uint64_t non_finite_count_ = 0;
  double mean_ = 0.0;
  double m2_ = 0.0;
  double min_ = 0.0;
  double max_ = 0.0;
};

struct Interval {
  double low = 0.0;
  double high = 0.0;
  bool low_clamped = false;
  bool high_clamped = false;
};

struct Summary {
  std::uint64_t n = 0;
  double center = 0.0;
  double standard_deviation = 0.0;
  double standard_error = 0.0;
  double critical_value = 0.0;
  Interval interval;
  bool has_interval = false;
  bool point_interval = false;
};

double normal_quantile(double probability);
double student_t_cdf(double t, double degrees_of_freedom);
double student_t_quantile(double probability, double degrees_of_freedom);

// Computes a Student-t mean interval from already-accumulated sufficient
// statistics. For n == 1 the interval is explicitly a point interval and the
// caller must still treat the batch as non-citable.
Summary summarize(const RunningStats& stats, double confidence_level,
                  std::optional<double> domain_min = std::nullopt,
                  std::optional<double> domain_max = std::nullopt);

Summary summarize(const std::vector<double>& values, double confidence_level,
                  std::optional<double> domain_min = std::nullopt,
                  std::optional<double> domain_max = std::nullopt);

}  // namespace rsdiag

