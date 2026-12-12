#include <gtest/gtest.h>

#include "rsdiag/diagnostic.hpp"
#include "rsdiag/stats.hpp"

#include <cmath>
#include <limits>
#include <numeric>
#include <sstream>
#include <vector>

namespace {

using namespace rsdiag;

BatchRecord make_batch(const std::string& id, const std::string& group,
                       std::vector<double> values, std::uint64_t requested = 10000) {
  BatchRecord batch;
  batch.batch_id = id;
  batch.subject_group = group;
  batch.requested_samples = requested;
  batch.accepted_values = std::move(values);
  return batch;
}

std::vector<double> deterministic_values(std::size_t count, double mean,
                                         double stride = 0.0) {
  std::vector<double> values;
  values.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const double offset = static_cast<double>(i % 11) - 5.0;
    const double slope = stride == 0.0 ? 0.0 : stride * static_cast<double>(i);
    values.push_back(mean + offset + slope);
  }
  return values;
}

TEST(StatsTest, StudentTQuantilesMatchPublishedValues) {
  EXPECT_NEAR(student_t_quantile(0.975, 1.0), 12.706204736174705, 1e-10);
  EXPECT_NEAR(student_t_quantile(0.975, 10.0), 2.228138851986274, 1e-10);
  EXPECT_NEAR(student_t_quantile(0.975, 30.0), 2.042272456301237, 1e-10);
  EXPECT_NEAR(student_t_quantile(0.975, 1000.0), 1.962339080826407, 1e-9);
}

TEST(StatsTest, RunningStatsAndSummary) {
  RunningStats stats;
  for (const double value : {1.0, 2.0, 3.0, 4.0, 5.0}) stats.add(value);
  EXPECT_EQ(stats.count(), 5u);
  EXPECT_DOUBLE_EQ(stats.mean(), 3.0);
  EXPECT_DOUBLE_EQ(stats.variance(), 2.5);
  const Summary summary = summarize(stats, 0.95);
  EXPECT_DOUBLE_EQ(summary.center, 3.0);
  EXPECT_LT(summary.interval.low, summary.center);
  EXPECT_GT(summary.interval.high, summary.center);
  EXPECT_FALSE(summary.point_interval);
}

TEST(DiagnosticTest, ZeroAcceptHasNoCenterAndIsNotPooled) {
  Policy policy;
  policy.min_citable_effective_n = 20;
  const auto report = diagnose_batches(
      {make_batch("zero", "G", {}),
       make_batch("good", "G", deterministic_values(40, 50.0))},
      policy);
  ASSERT_EQ(report.batches.size(), 2u);
  const auto& zero = report.batches[0];
  EXPECT_TRUE(zero.flags.zero_accept);
  EXPECT_EQ(zero.special_case, "zero_accept");
  EXPECT_FALSE(zero.citable);
  EXPECT_TRUE(zero.requires_resample);
  EXPECT_FALSE(zero.has_center);
  EXPECT_FALSE(zero.has_interval);
  EXPECT_DOUBLE_EQ(zero.acceptance_rate, 0.0);
  EXPECT_EQ(report.overall.included_sample_count, 40u);
  EXPECT_EQ(report.summary.non_citable_samples_in_primary_estimate, 0u);
  ASSERT_EQ(report.summary.non_citable_batches, 1u);
}

TEST(DiagnosticTest, SingleAcceptIsPointEstimateButNotCitable) {
  Policy policy;
  const auto report = diagnose_batches(
      {make_batch("single", "G", {47.0}), make_batch("good", "G", deterministic_values(40, 47.0))},
      policy);
  const auto& single = report.batches[0];
  EXPECT_TRUE(single.flags.single_accept);
  EXPECT_EQ(single.special_case, "single_accept");
  EXPECT_FALSE(single.citable);
  EXPECT_TRUE(single.requires_resample);
  ASSERT_TRUE(single.has_center);
  EXPECT_DOUBLE_EQ(single.summary.center, 47.0);
  ASSERT_TRUE(single.has_interval);
  EXPECT_DOUBLE_EQ(single.summary.interval.low, 47.0);
  EXPECT_DOUBLE_EQ(single.summary.interval.high, 47.0);
}

TEST(DiagnosticTest, ConstantAndNarrowValuesAreExplicitlyDegenerate) {
  Policy policy;
  BatchRecord constant = make_batch("constant", "G", std::vector<double>(40, 55.0));
  BatchRecord narrow = make_batch("narrow", "G", {});
  for (int i = 0; i < 40; ++i) narrow.accepted_values.push_back(55.0 + i * 1e-12);
  const auto report = diagnose_batches(
      {std::move(constant), std::move(narrow)},
      policy);
  ASSERT_EQ(report.batches.size(), 2u);
  for (const auto& batch : report.batches) {
    EXPECT_TRUE(batch.flags.degenerate);
    EXPECT_FALSE(batch.citable);
    EXPECT_EQ(batch.reason_code, "degenerate_values");
    EXPECT_TRUE(batch.has_center);
    EXPECT_TRUE(batch.has_interval);
    EXPECT_TRUE(std::isfinite(batch.summary.center));
    EXPECT_TRUE(std::isfinite(batch.summary.interval.low));
    EXPECT_TRUE(std::isfinite(batch.summary.interval.high));
    EXPECT_GE(batch.summary.interval.low, 0.0);
    EXPECT_LE(batch.summary.interval.high, 120.0);
  }
  EXPECT_TRUE(report.batches[0].flags.constant_values);
  EXPECT_TRUE(report.batches[1].flags.narrow_range);
  EXPECT_EQ(report.overall.included_sample_count, 0u);
}

TEST(DiagnosticTest, EndpointValuesRemainFiniteAndDistinguishable) {
  Policy policy;
  std::vector<double> values;
  values.push_back(0.0);
  values.push_back(120.0);
  for (int i = 0; i < 38; ++i) values.push_back(40.0 + (i % 9));
  const auto report = diagnose_batches({make_batch("edge", "G", std::move(values))}, policy);
  const auto& batch = report.batches[0];
  EXPECT_TRUE(batch.flags.endpoint_low);
  EXPECT_TRUE(batch.flags.endpoint_high);
  EXPECT_EQ(batch.special_case, "endpoint_boundary");
  EXPECT_TRUE(batch.citable);
  ASSERT_TRUE(batch.has_interval);
  EXPECT_GE(batch.summary.interval.low, policy.domain_min);
  EXPECT_LE(batch.summary.interval.high, policy.domain_max);
  EXPECT_TRUE(std::isfinite(batch.summary.center));
}

TEST(DiagnosticTest, OutOfDomainValuesDoNotProduceReversedClampedInterval) {
  Policy policy;
  std::vector<double> values;
  for (int i = 0; i < 40; ++i) values.push_back(130.0 + (i % 5));
  const auto report = diagnose_batches(
      {make_batch("outside", "G", std::move(values))}, policy);
  const auto& batch = report.batches[0];
  EXPECT_FALSE(batch.citable);
  EXPECT_EQ(batch.reason_code, "invalid_domain");
  ASSERT_TRUE(batch.has_interval);
  EXPECT_LE(batch.summary.interval.low, batch.summary.interval.high);
  EXPECT_FALSE(batch.flags.interval_low_clamped);
  EXPECT_FALSE(batch.flags.interval_high_clamped);
}

TEST(DiagnosticTest, SmallSampleIntervalIsWiderThanLargeSampleAtSameSpread) {
  Policy policy;
  // Equal finite-population spread: both samples use the same offsets repeated.
  std::vector<double> small;
  std::vector<double> large;
  for (int i = 0; i < 15; ++i) small.push_back(50.0 + (i % 7) - 3.0);
  for (int i = 0; i < 200; ++i) large.push_back(50.0 + (i % 7) - 3.0);
  const auto report = diagnose_batches(
      {make_batch("small", "G", std::move(small)),
       make_batch("large", "G", std::move(large))},
      policy);
  const double small_width = report.batches[0].summary.interval.high -
                             report.batches[0].summary.interval.low;
  const double large_width = report.batches[1].summary.interval.high -
                             report.batches[1].summary.interval.low;
  EXPECT_GT(small_width, large_width);
  EXPECT_EQ(report.batches[0].effective_n, 15u);
  EXPECT_EQ(report.batches[1].effective_n, 200u);
}

TEST(DiagnosticTest, JointScaleChangesDoNotChangeRateOrSummary) {
  Policy policy;
  BatchRecord base = make_batch("b", "G", deterministic_values(60, 52.0, 0.01));
  BatchRecord scaled = base;
  scaled.batch_id = "b-scaled";
  scaled.proposal_scale = base.proposal_scale * 4.0;
  scaled.target_shape = base.target_shape * 4.0;
  const auto report = diagnose_batches({base, scaled}, policy);
  const auto& a = report.batches[0];
  const auto& b = report.batches[1];
  EXPECT_EQ(a.accepted_count, b.accepted_count);
  EXPECT_DOUBLE_EQ(a.acceptance_rate, b.acceptance_rate);
  EXPECT_DOUBLE_EQ(a.summary.center, b.summary.center);
  EXPECT_DOUBLE_EQ(a.summary.interval.low, b.summary.interval.low);
  EXPECT_DOUBLE_EQ(a.summary.interval.high, b.summary.interval.high);
  EXPECT_EQ(a.citable, b.citable);
}

TEST(DiagnosticTest, RebatchingPreservesGroupAndOverallCenters) {
  Policy policy;
  std::vector<double> values = deterministic_values(400, 61.0);
  std::vector<BatchRecord> split_two;
  std::vector<BatchRecord> split_four;
  for (int i = 0; i < 2; ++i) {
    std::vector<double> part(values.begin() + i * 200, values.begin() + (i + 1) * 200);
    split_two.push_back(make_batch("t" + std::to_string(i), "G", std::move(part)));
  }
  for (int i = 0; i < 4; ++i) {
    std::vector<double> part(values.begin() + i * 100, values.begin() + (i + 1) * 100);
    split_four.push_back(make_batch("f" + std::to_string(i), "G", std::move(part)));
  }
  const auto report_two = diagnose_batches(split_two, policy);
  const auto report_four = diagnose_batches(split_four, policy);
  ASSERT_EQ(report_two.groups.size(), 1u);
  ASSERT_EQ(report_four.groups.size(), 1u);
  EXPECT_NEAR(report_two.groups[0].summary.center,
              report_four.groups[0].summary.center, 1e-12);
  EXPECT_NEAR(report_two.overall.summary.center,
              report_four.overall.summary.center, 1e-12);
  EXPECT_EQ(report_two.groups[0].included_sample_count, 400u);
  EXPECT_EQ(report_four.groups[0].included_sample_count, 400u);
}

TEST(DiagnosticTest, NonCitableBatchesRemainVisibleButDoNotAffectAggregate) {
  Policy policy;
  std::vector<double> good = deterministic_values(50, 50.0);
  BatchRecord bad = make_batch("bad", "G", std::vector<double>(50, 90.0));
  const auto with_bad = diagnose_batches(
      {make_batch("good", "G", good), std::move(bad)}, policy);
  const auto without_bad = diagnose_batches({make_batch("good", "G", good)}, policy);
  EXPECT_EQ(with_bad.groups[0].non_citable_batch_count, 1u);
  EXPECT_DOUBLE_EQ(with_bad.groups[0].summary.center,
                   without_bad.groups[0].summary.center);
  EXPECT_EQ(with_bad.summary.non_citable_samples_in_primary_estimate, 0u);
  ASSERT_EQ(with_bad.batches.size(), 2u);
  EXPECT_EQ(with_bad.batches[1].batch_id, "bad");
  EXPECT_FALSE(with_bad.batches[1].citable);
}

TEST(DiagnosticTest, LedgerComparisonDetectsAndAcceptsMatchingValues) {
  Policy policy;
  const auto baseline = diagnose_batches(
      {make_batch("x", "G", deterministic_values(80, 44.0))}, policy);
  const auto& diagnostic = baseline.batches[0];
  LedgerEntry ledger;
  ledger.present = true;
  ledger.batch_id = "x";
  ledger.accepted_count = diagnostic.accepted_count;
  ledger.acceptance_rate = diagnostic.acceptance_rate;
  ledger.center = diagnostic.summary.center;
  ledger.interval_low = diagnostic.summary.interval.low;
  ledger.interval_high = diagnostic.summary.interval.high;
  ledger.effective_n = diagnostic.effective_n;
  ledger.citable = diagnostic.citable;
  ledger.reason_category = diagnostic.reason_code;
  ledger.special_case = diagnostic.special_case;
  const auto matching = diagnose_batches(
      {make_batch("x", "G", deterministic_values(80, 44.0))}, policy, {ledger});
  EXPECT_TRUE(matching.summary.all_ledger_checks_pass);
  EXPECT_EQ(matching.summary.center_mismatch_batches, 0u);

  ledger.center = diagnostic.summary.center + 1.0;
  const auto mismatching = diagnose_batches(
      {make_batch("x", "G", deterministic_values(80, 44.0))}, policy, {ledger});
  EXPECT_FALSE(mismatching.summary.all_ledger_checks_pass);
  EXPECT_EQ(mismatching.summary.center_mismatch_batches, 1u);
}

TEST(DiagnosticTest, LedgerComparisonUsesTrueRelativeErrorNearZero) {
  Policy policy;
  std::vector<double> values;
  for (int i = 0; i < 40; ++i) values.push_back(0.01 + (i % 5) * 1e-4);
  const auto baseline = diagnose_batches({make_batch("small-center", "G", values)}, policy);
  const auto& diagnostic = baseline.batches[0];

  LedgerEntry ledger;
  ledger.present = true;
  ledger.batch_id = diagnostic.batch_id;
  ledger.accepted_count = diagnostic.accepted_count;
  ledger.acceptance_rate = diagnostic.acceptance_rate;
  ledger.center = diagnostic.summary.center;
  ledger.interval_low = diagnostic.summary.interval.low;
  ledger.interval_high = diagnostic.summary.interval.high;
  ledger.effective_n = diagnostic.effective_n;
  ledger.citable = diagnostic.citable;
  ledger.reason_category = diagnostic.reason_code;
  ledger.special_case = diagnostic.special_case;

  // This offset is well below the old max(1, |reference|) absolute floor, but it
  // is a relative error above 1e-6 for a center close to 0.01.
  ledger.center = diagnostic.summary.center + 1e-7;
  const auto report = diagnose_batches(
      {make_batch("small-center", "G", values)}, policy, {ledger});
  EXPECT_EQ(report.summary.center_mismatch_batches, 1u);
  EXPECT_FALSE(report.summary.all_ledger_checks_pass);
}

TEST(DiagnosticTest, ReasonAliasesAreNormalized) {
  EXPECT_EQ(normalize_reason_code("zero_acceptance"), "zero_accept");
  EXPECT_EQ(normalize_reason_code("no accepted samples"), "zero_accept");
  EXPECT_EQ(normalize_reason_code("single-accepted-sample"), "single_accept");
  EXPECT_EQ(normalize_reason_code("constant_values"), "degenerate_values");
  EXPECT_EQ(normalize_reason_code("insufficient_n"), "insufficient_effective_samples");
  EXPECT_EQ(normalize_reason_code(""), "");
  EXPECT_EQ(normalize_reason_code("citable"), "");
}

TEST(DiagnosticTest, JsonReportIsStructurallyValid) {
  Policy policy;
  const auto report = diagnose_batches(
      {make_batch("good", "G", deterministic_values(40, 51.0)),
       make_batch("zero", "G", {})},
      policy);
  std::istringstream input(report_to_json(report));
  JsonReader reader(input);
  const Json root = reader.read_value();
  EXPECT_TRUE(root.is_object());
  EXPECT_TRUE(reader.at_end());
  ASSERT_TRUE(root.contains("batches"));
  ASSERT_TRUE(root.contains("groups"));
  ASSERT_TRUE(root.contains("overall_estimate"));
  ASSERT_TRUE(root.at("batches").is_array());
  ASSERT_EQ(root.at("batches").array().size(), 2u);
  EXPECT_TRUE(root.at("batches").array()[0].contains("center"));
}

}  // namespace
