#include "seedlab/kernel.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

using namespace seedlab;

namespace {

Observation make_row(const std::string& batch, long long day, long long count,
                     long long sample, std::size_t order) {
  Observation row;
  row.batch_id = batch;
  row.source_order = order;
  row.source_line = static_cast<int>(order + 1);
  row.has_day = true;
  row.day = day;
  row.has_storage_days = true;
  row.storage_days = day;
  row.germinated = count;
  row.sample_size = sample;
  row.temperature = "20";
  return row;
}

BatchResult find_batch(const std::vector<BatchResult>& results, const std::string& id) {
  for (const BatchResult& result : results) {
    if (result.batch_id == id) return result;
  }
  return {};
}

}  // namespace

TEST(KernelTest, PoolsRepeatedBinomialObservations) {
  LoadedData data;
  for (long long day = 1; day <= 10; ++day) {
    data.observations.push_back(make_row("N1", day, 8, 10, static_cast<std::size_t>(day - 1)));
  }
  KernelOptions options;
  options.min_observation_days = 5;
  options.min_total_samples = 50;
  std::vector<BatchResult> results = analyze(data, options);
  ASSERT_EQ(results.size(), 1u);
  const BatchResult& result = results[0];
  EXPECT_NEAR(result.estimate, 0.8, 0.01);
  EXPECT_GT(result.upper, result.lower);
  EXPECT_EQ(result.total_germinated, 80);
  EXPECT_EQ(result.total_samples, 100);
  EXPECT_FALSE(result.needs_sampling);
}

TEST(KernelTest, ZeroBatchHasStableZeroBandResponse) {
  LoadedData data;
  for (long long day = 1; day <= 90; ++day) {
    data.observations.push_back(make_row("Z1", day, 0, 20, static_cast<std::size_t>(day - 1)));
  }
  std::vector<BatchResult> results = analyze(data);
  const BatchResult result = find_batch(results, "Z1");
  EXPECT_TRUE(result.all_zero);
  EXPECT_LE(result.estimate, 1.0 / 20.0);
  EXPECT_GT(result.estimate, 0.0);
  EXPECT_EQ(result.daily.size(), 90u);
  double first = result.daily.front().estimate;
  double last = result.daily.back().estimate;
  EXPECT_DOUBLE_EQ(first, last);
  EXPECT_LE(std::abs(last - first), 0.05 * (1.0 / 20.0));
  EXPECT_GT(result.upper - result.lower, 0.0);
  EXPECT_TRUE(result.needs_sampling);
  EXPECT_TRUE(std::find(result.reasons.begin(), result.reasons.end(),
                        "zero_count_with_sparse_sample") != result.reasons.end());
}

TEST(KernelTest, OneDayBatchHasNonDegenerateIntervalAndResample) {
  LoadedData data;
  data.observations.push_back(make_row("O1", 1, 17, 20, 0));
  std::vector<BatchResult> results = analyze(data);
  const BatchResult result = find_batch(results, "O1");
  EXPECT_TRUE(result.single_observation);
  EXPECT_GT(result.upper - result.lower, 1e-6);
  EXPECT_TRUE(result.needs_sampling);
  EXPECT_EQ(result.reasons.front(), "single_observation");
}

TEST(KernelTest, ScaleShiftIsMarkedAndUsesSameCaliber) {
  LoadedData data;
  std::size_t order = 0;
  for (long long day = 1; day <= 20; ++day) {
    data.observations.push_back(make_row("S1", day, 16, 20, order++));
  }
  for (long long day = 21; day <= 40; ++day) {
    data.observations.push_back(make_row("S1", day, 160, 200, order++));
  }
  std::vector<BatchResult> results = analyze(data);
  const BatchResult result = find_batch(results, "S1");
  ASSERT_EQ(result.scale_change_count, 1);
  EXPECT_EQ(result.events.front().type, "sample_scale_change");
  EXPECT_EQ(result.events.front().observation_index, 21);
  EXPECT_EQ(result.events.front().from_sample, 20);
  EXPECT_EQ(result.events.front().to_sample, 200);
  EXPECT_NEAR(result.estimate, 0.8, 0.01);
  const double jump = std::abs(result.daily[20].estimate - result.daily[19].estimate);
  EXPECT_LE(jump, 1.5 * 0.8);
  EXPECT_FALSE(result.needs_sampling);
}

TEST(KernelTest, LateShiftWithoutEnoughPostRowsIsListed) {
  LoadedData data;
  std::size_t order = 0;
  for (long long day = 1; day <= 80; ++day) {
    const long long sample = day < 78 ? 50 : 200;
    const long long count = day < 78 ? 40 : 160;
    data.observations.push_back(make_row("S2", day, count, sample, order++));
  }
  std::vector<BatchResult> results = analyze(data);
  const BatchResult result = find_batch(results, "S2");
  EXPECT_EQ(result.scale_change_count, 1);
  EXPECT_LT(result.post_shift_days, 10);
  EXPECT_TRUE(result.needs_sampling);
  EXPECT_TRUE(std::find(result.reasons.begin(), result.reasons.end(),
                        "post_shift_insufficient_observations") != result.reasons.end());
}

TEST(KernelTest, InterruptionGapIsMarkedAndDoesNotResetState) {
  LoadedData data;
  long long day = 1;
  std::size_t order = 0;
  for (int index = 0; index < 10; ++index) {
    data.observations.push_back(make_row("I1", day++, 80, 100, order++));
  }
  day += 9;  // Nine missing storage days.
  for (int index = 0; index < 10; ++index) {
    data.observations.push_back(make_row("I1", day++, 80, 100, order++));
  }
  std::vector<BatchResult> results = analyze(data);
  const BatchResult result = find_batch(results, "I1");
  EXPECT_EQ(result.interruption_count, 1);
  EXPECT_EQ(result.events.back().type, "observation_interruption");
  EXPECT_EQ(result.events.back().gap_days, 9);
  EXPECT_NEAR(result.estimate, 0.8, 0.01);
  EXPECT_EQ(result.daily[10].gap_days, 9);
  EXPECT_TRUE(result.daily[10].interruption_before);
}

TEST(KernelTest, AmpleHistoryInterruptionIsEventButNotResampleOnlyForGap) {
  LoadedData data;
  std::size_t order = 0;
  long long day = 1;
  for (int index = 0; index < 45; ++index) {
    data.observations.push_back(make_row("I2", day++, 90, 100, order++));
  }
  day += 11;
  for (int index = 0; index < 3; ++index) {
    data.observations.push_back(make_row("I2", day++, 90, 100, order++));
  }
  std::vector<BatchResult> results = analyze(data);
  const BatchResult result = find_batch(results, "I2");
  EXPECT_EQ(result.interruption_count, 1);
  EXPECT_EQ(result.observation_count, 48);
  EXPECT_GE(result.total_samples, 1000);
  EXPECT_FALSE(result.needs_sampling);
  EXPECT_TRUE(result.reasons.empty());
}

TEST(KernelTest, OutputIsIndependentOfInputRowOrder) {
  auto build = [](bool reversed) {
    LoadedData data;
    std::vector<long long> days;
    for (long long day = 1; day <= 60; ++day) days.push_back(day);
    if (reversed) std::reverse(days.begin(), days.end());
    std::size_t order = 0;
    for (long long day : days) {
      data.observations.push_back(make_row("O2", day, day % 2 == 0 ? 8 : 7, 10, order++));
    }
    return data;
  };
  std::vector<BatchResult> first = analyze(build(false));
  std::vector<BatchResult> second = analyze(build(true));
  ASSERT_EQ(first.size(), second.size());
  EXPECT_DOUBLE_EQ(first[0].estimate, second[0].estimate);
  EXPECT_EQ(first[0].daily.size(), second[0].daily.size());
  for (std::size_t i = 0; i < first[0].daily.size(); ++i) {
    EXPECT_EQ(first[0].daily[i].day, second[0].daily[i].day);
    EXPECT_DOUBLE_EQ(first[0].daily[i].estimate, second[0].daily[i].estimate);
  }
}

TEST(KernelTest, EqualTimeRowsUseDeterministicContentOrder) {
  auto build = [](bool reversed) {
    LoadedData data;
    Observation low_count = make_row("D1", 1, 1, 10, 0);
    Observation high_count = make_row("D1", 1, 9, 10, 1);
    if (reversed) {
      data.observations.push_back(high_count);
      data.observations.push_back(low_count);
    } else {
      data.observations.push_back(low_count);
      data.observations.push_back(high_count);
    }
    return data;
  };

  std::vector<BatchResult> ordered = analyze(build(false));
  std::vector<BatchResult> reversed = analyze(build(true));
  ASSERT_EQ(ordered.size(), 1u);
  ASSERT_EQ(reversed.size(), 1u);
  ASSERT_EQ(ordered[0].daily.size(), 2u);
  ASSERT_EQ(reversed[0].daily.size(), 2u);
  EXPECT_EQ(ordered[0].daily[0].germinated, 1);
  EXPECT_EQ(ordered[0].daily[1].germinated, 9);
  EXPECT_EQ(reversed[0].daily[0].germinated, 1);
  EXPECT_EQ(reversed[0].daily[1].germinated, 9);
  EXPECT_DOUBLE_EQ(ordered[0].estimate, reversed[0].estimate);
  EXPECT_DOUBLE_EQ(ordered[0].daily[0].estimate, reversed[0].daily[0].estimate);
  EXPECT_DOUBLE_EQ(ordered[0].daily[1].estimate, reversed[0].daily[1].estimate);
}
