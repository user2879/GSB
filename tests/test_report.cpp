#include "bridge/report.hpp"

#include <cmath>

#include <gtest/gtest.h>

TEST(Report, AccuracyThresholdsAndBoundaryCounts) {
  bridge::ErrorPolicy policy;
  bridge::BatchAccumulator accumulator(policy, 16);
  for (int i = 0; i < 1000; ++i) {
    const double error = i < 999 ? 1e-7 : 5e-4;
    accumulator.add_success(true, 1.0, 1.0 + error, 20.0, 100.0, 3.0,
                            static_cast<std::uint64_t>(i));
  }
  accumulator.add_non_ok(20.0, 100.0, 3.0, 1000, "OUT_OF_RANGE");
  bridge::BatchErrorReport report = accumulator.finish(1, "B1");
  EXPECT_EQ(report.points, 1001U);
  EXPECT_EQ(report.compared_points, 1000U);
  EXPECT_EQ(report.within_tight, 999U);
  EXPECT_EQ(report.within_loose, 1000U);
  EXPECT_TRUE(report.accuracy_ok(policy));
  EXPECT_EQ(report.out_of_range_points, 1U);
}

TEST(Report, KeepsLargestErrorsWhenCapIsExceeded) {
  bridge::ErrorPolicy policy;
  bridge::BatchAccumulator accumulator(policy, 3);
  for (int i = 0; i < 20; ++i) {
    accumulator.add_success(true, 0.0, static_cast<double>(i + 1) * 1e-5,
                            10.0 + i, 20.0, 30.0,
                            static_cast<std::uint64_t>(i));
  }
  bridge::BatchErrorReport report = accumulator.finish(2, "B2");
  ASSERT_EQ(report.overlimits.size(), 3U);
  EXPECT_EQ(report.overlimit_total, 20U);
  EXPECT_EQ(report.overlimit_dropped, 17U);
  EXPECT_NEAR(report.overlimits[0].abs_error, 20e-5, 1e-15);
  EXPECT_NEAR(report.overlimits[1].abs_error, 19e-5, 1e-15);
  EXPECT_NEAR(report.overlimits[2].abs_error, 18e-5, 1e-15);
  EXPECT_EQ(report.overlimits[0].batch_index, 2U);
  EXPECT_EQ(report.overlimits[0].batch_id, "B2");
}

TEST(Report, AccuracyFailsWhenEveryPointIsOutsideLooseTolerance) {
  bridge::ErrorPolicy policy;
  bridge::BatchAccumulator accumulator(policy, 0);
  accumulator.add_success(true, 0.0, 2e-3, 1.0, 2.0, 3.0, 0);
  const bridge::BatchErrorReport report = accumulator.finish(1, "B");
  EXPECT_FALSE(report.accuracy_ok(policy));
  EXPECT_EQ(report.within_loose, 0U);
  EXPECT_EQ(report.overlimit_dropped, 1U);
}

TEST(Report, MergeKeepsGlobalLargestErrorsAcrossChunks) {
  bridge::ErrorPolicy policy;
  bridge::BatchAccumulator first(policy, 10);
  bridge::BatchAccumulator second(policy, 10);
  for (int i = 1; i <= 20; ++i) {
    first.add_success(true, 0.0, static_cast<double>(i) * 1e-5, 1.0, 2.0,
                      3.0, static_cast<std::uint64_t>(i));
  }
  for (int i = 21; i <= 40; ++i) {
    second.add_success(true, 0.0, static_cast<double>(i) * 1e-5, 4.0, 5.0,
                       6.0, static_cast<std::uint64_t>(i));
  }
  bridge::BatchErrorReport merged = first.finish(1, "B");
  bridge::merge_batch_reports(merged, second.finish(1, "B"), 3);
  ASSERT_EQ(merged.overlimits.size(), 3U);
  EXPECT_EQ(merged.overlimit_total, 40U);
  EXPECT_EQ(merged.overlimit_dropped, 37U);
  EXPECT_NEAR(merged.overlimits[0].abs_error, 40e-5, 1e-15);
  EXPECT_NEAR(merged.overlimits[1].abs_error, 39e-5, 1e-15);
  EXPECT_NEAR(merged.overlimits[2].abs_error, 38e-5, 1e-15);
}
