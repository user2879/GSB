#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#include "rainfall/estimator.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    ++g_failures;
    std::cerr << "FAIL: " << message << '\n';
  }
}

bool close_to(double value, double expected, double tolerance) {
  return std::fabs(value - expected) <= tolerance * std::fabs(expected);
}

rainfall::Record valid_record(const std::string& station, double duration,
                              double reading) {
  return rainfall::Record{station, duration, reading, false};
}

rainfall::Record missing_record(const std::string& station) {
  return rainfall::Record{station, 1.0, 0.0, true};
}

void test_ring_buffer() {
  rainfall::RingBuffer buffer(3);
  check(buffer.size() == 0, "ring starts empty");
  buffer.push(1.0);
  buffer.push(2.0);
  buffer.push(3.0);
  check(buffer.full(), "ring fills to capacity");
  buffer.push(4.0);
  check(buffer.size() == 3, "ring stays bounded");
  double total = 0.0;
  for (double value : buffer.data()) total += value;
  check(std::fabs(total - 9.0) < 1e-12, "ring overwrites oldest entry");
}

void test_constant_series_converges() {
  rainfall::OnlineEstimator estimator;
  for (int index = 0; index < 200; ++index) {
    estimator.process(valid_record("S" + std::to_string(index % 4), 1.0, 10.0));
  }
  const rainfall::Summary& summary = estimator.summary();
  check(close_to(summary.stable_estimate, 10.0, 1e-9),
        "constant series converges to 10");
  check(summary.capped_records == 0, "constant series never caps");
}

void test_missing_records_keep_slot() {
  rainfall::OnlineEstimator estimator;
  std::vector<rainfall::Estimate> outputs;
  for (int index = 0; index < 30; ++index) {
    rainfall::Record record =
        index % 3 == 0 ? missing_record("S0") : valid_record("S0", 1.0, 5.0);
    outputs.push_back(estimator.process(record));
  }
  check(outputs.size() == 30, "output length equals record count");
  std::uint64_t missing_slots = 0;
  for (const auto& estimate : outputs) {
    if (!estimate.valid_record) ++missing_slots;
  }
  check(missing_slots == 10, "every missing record occupies an output slot");
  check(estimator.summary().missing_records == 10,
        "missing records are counted, not skipped");
}

void test_unequal_period_normalization() {
  rainfall::OnlineEstimator estimator(1.0);
  estimator.process(valid_record("S0", 2.0, 20.0));  // 10 per standard period
  estimator.process(valid_record("S0", 0.5, 5.0));   // 10 per standard period
  const rainfall::Summary& summary = estimator.summary();
  check(close_to(summary.stable_estimate, 10.0, 1e-9),
        "unequal periods are standardized before averaging");
}

void test_extreme_value_is_capped_not_dropped() {
  rainfall::OnlineEstimator estimator;
  for (int index = 0; index < 64; ++index) {
    estimator.process(valid_record("S0", 1.0, 5.0));
  }
  estimator.process(valid_record("S0", 1.0, 5000.0));  // 1000x median
  const rainfall::Summary& summary = estimator.summary();
  check(summary.discarded_records == 0, "no valid record is discarded");
  check(summary.capped_records >= 1, "extreme reading is winsorized");
  check(summary.stable_estimate < 20.0,
        "extreme reading cannot hijack the regional estimate");
}

void test_bounded_memory() {
  rainfall::OnlineEstimator estimator;
  for (int index = 0; index < 10000; ++index) {
    estimator.process(
        valid_record("S" + std::to_string(index % 8), 1.0, 4.0));
  }
  const std::uint64_t bytes_10k = estimator.resident_bytes();
  for (int index = 0; index < 90000; ++index) {
    estimator.process(
        valid_record("S" + std::to_string(index % 8), 1.0, 4.0));
  }
  const std::uint64_t bytes_100k = estimator.resident_bytes();
  check(bytes_100k <= bytes_10k * 2,
        "10x more records never double resident memory");
}

void test_deterministic_replay() {
  auto run = [](int salt) {
    rainfall::OnlineEstimator estimator;
    std::vector<double> values;
    for (int index = 0; index < 500; ++index) {
      const double reading =
          8.0 + static_cast<double>((index * 37 + salt * 11) % 7) - 3.0;
      const rainfall::Estimate estimate = estimator.process(
          valid_record("S" + std::to_string(index % 5), 1.0, reading));
      values.push_back(estimate.estimate);
    }
    return values;
  };
  const auto first = run(1);
  const auto second = run(1);
  check(first == second, "repeated replay yields identical estimates");
  const auto different = run(2);
  check(different != first, "sanity: different stream can differ");
}

void test_weights_are_altitude_weighted() {
  rainfall::OnlineEstimator estimator;
  estimator.set_station_weight("LOW", 1.0);
  estimator.set_station_weight("HIGH", 3.0);
  for (int index = 0; index < 200; ++index) {
    const std::string station = index % 2 == 0 ? "LOW" : "HIGH";
    estimator.process(valid_record(station, 1.0,
                                   index % 2 == 0 ? 4.0 : 8.0));
  }
  const double expected = (1.0 * 4.0 + 3.0 * 8.0) / 4.0;  // 7.0
  check(close_to(estimator.summary().stable_estimate, expected, 0.05),
        "altitude weights drive the regional mean");
}

void test_intervals_shrink_and_cover() {
  rainfall::OnlineEstimator estimator;
  std::vector<rainfall::Estimate> outputs;
  std::uint64_t state = 12345;
  for (int index = 0; index < 4000; ++index) {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    const double noise =
        static_cast<double>(state % 2000) / 1000.0 - 1.0;  // [-1,1]
    const double reading = 10.0 + 1.5 * noise;
    outputs.push_back(
        estimator.process(valid_record("S" + std::to_string(index % 6), 1.0,
                                       reading)));
  }
  const double stable = outputs.back().estimate;
  std::uint64_t covered = 0;
  for (const auto& estimate : outputs) {
    if (stable >= estimate.lower && stable <= estimate.upper) ++covered;
  }
  const double coverage =
      static_cast<double>(covered) / static_cast<double>(outputs.size());
  check(coverage >= 0.86, "empirical 90% interval coverage reaches at least 86%");
  check(coverage <= 1.0, "coverage never exceeds 100%");
  check(outputs.back().width > 0.0, "long-run interval retains a finite width");
  check(outputs[200].width > outputs.back().width,
        "intervals contract as evidence accumulates");
}

void test_long_missing_run_keeps_output() {
  rainfall::OnlineEstimator estimator;
  for (int index = 0; index < 40; ++index) {
    estimator.process(valid_record("S0", 1.0, 6.0));
  }
  const double before = estimator.summary().stable_estimate;
  for (int index = 0; index < 35; ++index) {
    estimator.process(missing_record("S0"));
  }
  check(estimator.summary().total_records == 75,
        "long missing run still advances the sequence");
  check(std::fabs(estimator.summary().stable_estimate - before) < 1e-12,
        "missing run freezes the estimate rather than corrupting it");
}

}  // namespace

int main() {
  test_ring_buffer();
  test_constant_series_converges();
  test_missing_records_keep_slot();
  test_unequal_period_normalization();
  test_extreme_value_is_capped_not_dropped();
  test_bounded_memory();
  test_deterministic_replay();
  test_weights_are_altitude_weighted();
  test_intervals_shrink_and_cover();
  test_long_missing_run_keeps_output();

  if (g_failures == 0) {
    std::cout << "all unit tests passed\n";
    return 0;
  }
  std::cerr << g_failures << " unit test failure(s)\n";
  return 1;
}
