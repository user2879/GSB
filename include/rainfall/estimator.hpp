#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace rainfall {

// One arriving observation record, already tokenized by the input layer.
struct Record {
  std::string station_id;
  double duration = 0.0;  // observation-period length, in the file's units
  double reading = 0.0;   // raw gauge reading; ignored when missing
  bool missing = false;   // explicit missing marker
};

// Estimator state emitted after every record (including missing ones).
struct Estimate {
  std::uint64_t index = 0;          // 1-based arrival index
  bool valid_record = false;        // false for missing slots
  double estimate = 0.0;            // regional mean over one standard period
  double lower = 0.0;               // 90% interval lower bound
  double upper = 0.0;               // 90% interval upper bound
  double width = 0.0;               // upper - lower
  std::uint64_t valid_count = 0;    // non-missing records seen so far
};

// Bounded last-K ring buffer used for robust median / MAD bookkeeping.
class RingBuffer {
 public:
  explicit RingBuffer(std::size_t capacity = 64);

  void push(double value);
  bool full() const { return size_ == capacity_; }
  std::size_t size() const { return size_; }
  std::size_t capacity() const { return capacity_; }
  const std::vector<double>& data() const { return storage_; }

 private:
  std::vector<double> storage_;
  std::size_t capacity_;
  std::size_t head_ = 0;
  std::size_t size_ = 0;
};

struct StationState {
  double altitude_weight = 1.0;
  std::uint64_t valid_count = 0;
  double mean = 0.0;               // Welford mean of capped standardized values
  double m2 = 0.0;                 // Welford M2 accumulator
};

struct Summary {
  std::uint64_t total_records = 0;
  std::uint64_t valid_records = 0;
  std::uint64_t missing_records = 0;
  std::uint64_t capped_records = 0;    // values clamped, but never discarded
  std::uint64_t discarded_records = 0; // always zero in this implementation
  std::uint64_t station_count = 0;
  double stable_estimate = 0.0;
  double late_interval_width = 0.0;
  double late_half_width = 0.0;
  std::uint64_t resident_bytes = 0;
};

// Deterministic, bounded-memory online estimator.
//
// Every record advances the sequence exactly once. Missing records emit a
// repeated estimate instead of being dropped. Unequal periods are converted to
// a standard-period equivalent. Extreme readings are winsorized against a
// robust scale so that no valid record is ever discarded.
class OnlineEstimator {
 public:
  explicit OnlineEstimator(double standard_period = 1.0);

  void set_station_weight(const std::string& station_id, double weight);
  Estimate process(const Record& record);

 const Summary& summary() const { return summary_; }
  std::uint64_t record_index() const { return record_index_; }
  std::uint64_t resident_bytes() const;

 private:
  StationState& station_for(const std::string& station_id);
  void refresh_robust();
  Estimate build_estimate(bool valid_record);

  double standard_period_;
  std::map<std::string, StationState> stations_;
  std::uint64_t record_index_ = 0;
  std::uint64_t valid_total_ = 0;
  std::uint64_t capped_total_ = 0;
  double pooled_m2_ = 0.0;
  double pooled_mean_ = 0.0;
  double global_anchor_ = 0.0;      // rolling robust median (raw window)
  double global_scale_ = 0.0;       // pooled robust scale
  std::uint64_t since_refresh_ = 0;
  RingBuffer global_window_{40};
  RingBuffer startup_window_{10};
  bool startup_phase_ = true;
  RingBuffer width_window_{64};
  Estimate last_estimate_{};
  Summary summary_{};
};

}  // namespace rainfall
