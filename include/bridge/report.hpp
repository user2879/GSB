#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bridge {

struct ErrorPolicy {
  double tight = 1e-6;
  double loose = 1e-3;
  double tight_ratio = 0.999;
};

struct OverlimitRecord {
  std::uint64_t batch_index = 0;
  std::string batch_id;
  std::uint64_t point_index = 0;
  double temperature = 0.0;
  double traffic = 0.0;
  double age = 0.0;
  double coefficient = 0.0;
  double reference = 0.0;
  double abs_error = 0.0;
  const char* status = "OK";
};

struct BatchErrorReport {
  std::uint64_t points = 0;
  std::uint64_t ok_points = 0;
  std::uint64_t out_of_range_points = 0;
  std::uint64_t invalid_input_points = 0;
  std::uint64_t non_finite_points = 0;
  std::uint64_t compared_points = 0;
  std::uint64_t reference_missing_points = 0;
  std::uint64_t within_tight = 0;
  std::uint64_t within_loose = 0;
  std::uint64_t overlimit_total = 0;
  std::uint64_t overlimit_dropped = 0;
  double max_abs_error = 0.0;
  double mean_abs_error = 0.0;
  std::vector<OverlimitRecord> overlimits;

  double tight_ratio() const noexcept;
  double loose_ratio() const noexcept;
  bool accuracy_ok(const ErrorPolicy& policy) const noexcept;
};

class BatchAccumulator {
 public:
  BatchAccumulator(ErrorPolicy policy, std::size_t overlimit_cap);

  void add_success(bool has_reference, double reference, double coefficient,
                   double temperature, double traffic, double age,
                   std::uint64_t point_index);
  void add_non_ok(double temperature, double traffic, double age,
                  std::uint64_t point_index, const char* status);

  BatchErrorReport finish(std::uint64_t batch_index,
                          const std::string& batch_id);

  void reset();

 private:
  struct Candidate {
    std::uint64_t point_index = 0;
    double temperature = 0.0;
    double traffic = 0.0;
    double age = 0.0;
    double coefficient = 0.0;
    double reference = 0.0;
    double abs_error = 0.0;
  };

  struct HigherPriority {
    bool operator()(const Candidate& a, const Candidate& b) const noexcept {
      if (a.abs_error != b.abs_error) {
        return a.abs_error > b.abs_error;
      }
      return a.point_index < b.point_index;
    }
  };

  ErrorPolicy policy_;
  std::size_t cap_;
  BatchErrorReport report_;
  std::vector<Candidate> heap_;
  double sum_abs_error_ = 0.0;
};

void merge_batch_reports(BatchErrorReport& target, BatchErrorReport source,
                         std::size_t overlimit_cap);

}  // namespace bridge
