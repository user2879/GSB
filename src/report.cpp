#include "bridge/report.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace bridge {

double BatchErrorReport::tight_ratio() const noexcept {
  if (compared_points == 0) {
    return 0.0;
  }
  return static_cast<double>(within_tight) /
         static_cast<double>(compared_points);
}

double BatchErrorReport::loose_ratio() const noexcept {
  if (compared_points == 0) {
    return 0.0;
  }
  return static_cast<double>(within_loose) /
         static_cast<double>(compared_points);
}

bool BatchErrorReport::accuracy_ok(const ErrorPolicy& policy) const noexcept {
  if (compared_points == 0) {
    return false;
  }
  return reference_missing_points == 0 &&
         tight_ratio() >= policy.tight_ratio &&
         within_loose == compared_points;
}

BatchAccumulator::BatchAccumulator(ErrorPolicy policy,
                                   std::size_t overlimit_cap)
    : policy_(policy), cap_(overlimit_cap) {
  if (cap_ > 0) {
    heap_.reserve(cap_);
  }
}

void BatchAccumulator::add_success(bool has_reference, double reference,
                                   double coefficient, double temperature,
                                   double traffic, double age,
                                   std::uint64_t point_index) {
  ++report_.points;
  ++report_.ok_points;
  if (!has_reference || !std::isfinite(reference)) {
    ++report_.reference_missing_points;
    return;
  }
  if (!std::isfinite(coefficient)) {
    ++report_.non_finite_points;
    return;
  }

  ++report_.compared_points;
  const double error = std::abs(coefficient - reference);
  if (!std::isfinite(error)) {
    return;
  }
  sum_abs_error_ += error;
  report_.max_abs_error = std::max(report_.max_abs_error, error);
  if (error <= policy_.tight) {
    ++report_.within_tight;
  }
  if (error <= policy_.loose) {
    ++report_.within_loose;
  }
  if (!(error > policy_.tight)) {
    return;
  }

  ++report_.overlimit_total;
  if (cap_ == 0) {
    return;
  }

  Candidate candidate;
  candidate.point_index = point_index;
  candidate.temperature = temperature;
  candidate.traffic = traffic;
  candidate.age = age;
  candidate.coefficient = coefficient;
  candidate.reference = reference;
  candidate.abs_error = error;

  const HigherPriority higher;
  if (heap_.size() < cap_) {
    heap_.push_back(candidate);
    std::push_heap(heap_.begin(), heap_.end(), higher);
  } else {
    std::pop_heap(heap_.begin(), heap_.end(), higher);
    if (higher(candidate, heap_.back())) {
      heap_.back() = candidate;
    }
    std::push_heap(heap_.begin(), heap_.end(), higher);
  }
}

void BatchAccumulator::add_non_ok(double temperature, double traffic,
                                  double age, std::uint64_t point_index,
                                  const char* status) {
  (void)temperature;
  (void)traffic;
  (void)age;
  (void)point_index;
  ++report_.points;
  if (status != nullptr && std::string_view(status) == "OUT_OF_RANGE") {
    ++report_.out_of_range_points;
  } else if (status != nullptr &&
             std::string_view(status) == "NON_FINITE_RESULT") {
    ++report_.non_finite_points;
  } else {
    ++report_.invalid_input_points;
  }
}

BatchErrorReport BatchAccumulator::finish(std::uint64_t batch_index,
                                          const std::string& batch_id) {
  report_.overlimit_dropped = report_.overlimit_total -
                              static_cast<std::uint64_t>(heap_.size());
  if (report_.compared_points > 0) {
    report_.mean_abs_error = sum_abs_error_ /
                             static_cast<double>(report_.compared_points);
  }

  std::sort(heap_.begin(), heap_.end(), [](const Candidate& a,
                                           const Candidate& b) {
    if (a.abs_error != b.abs_error) {
      return a.abs_error > b.abs_error;
    }
    return a.point_index < b.point_index;
  });
  report_.overlimits.reserve(heap_.size());
  for (const Candidate& candidate : heap_) {
    OverlimitRecord record;
    record.batch_index = batch_index;
    record.batch_id = batch_id;
    record.point_index = candidate.point_index;
    record.temperature = candidate.temperature;
    record.traffic = candidate.traffic;
    record.age = candidate.age;
    record.coefficient = candidate.coefficient;
    record.reference = candidate.reference;
    record.abs_error = candidate.abs_error;
    record.status = "OK";
    report_.overlimits.push_back(std::move(record));
  }
  return std::move(report_);
}

void BatchAccumulator::reset() {
  report_ = BatchErrorReport{};
  heap_.clear();
  sum_abs_error_ = 0.0;
}

void merge_batch_reports(BatchErrorReport& target, BatchErrorReport source,
                         std::size_t overlimit_cap) {
  const std::uint64_t target_compared = target.compared_points;
  const std::uint64_t source_compared = source.compared_points;
  const double target_sum = target.mean_abs_error *
                            static_cast<double>(target_compared);
  const double source_sum = source.mean_abs_error *
                            static_cast<double>(source_compared);

  target.points += source.points;
  target.ok_points += source.ok_points;
  target.out_of_range_points += source.out_of_range_points;
  target.invalid_input_points += source.invalid_input_points;
  target.non_finite_points += source.non_finite_points;
  target.compared_points += source.compared_points;
  target.reference_missing_points += source.reference_missing_points;
  target.within_tight += source.within_tight;
  target.within_loose += source.within_loose;
  target.overlimit_total += source.overlimit_total;
  target.max_abs_error = std::max(target.max_abs_error, source.max_abs_error);
  if (target.compared_points > 0) {
    target.mean_abs_error =
        (target_sum + source_sum) / static_cast<double>(target.compared_points);
  }
  target.overlimits.insert(target.overlimits.end(),
                           std::make_move_iterator(source.overlimits.begin()),
                           std::make_move_iterator(source.overlimits.end()));
  std::sort(target.overlimits.begin(), target.overlimits.end(),
            [](const OverlimitRecord& a, const OverlimitRecord& b) {
              if (a.abs_error != b.abs_error) {
                return a.abs_error > b.abs_error;
              }
              return a.point_index < b.point_index;
            });
  if (target.overlimits.size() > overlimit_cap) {
    target.overlimits.resize(overlimit_cap);
  }
  target.overlimit_dropped =
      target.overlimit_total -
      static_cast<std::uint64_t>(target.overlimits.size());
}

}  // namespace bridge
