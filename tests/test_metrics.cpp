#include "seedlab/metrics.hpp"

#include <gtest/gtest.h>

using namespace seedlab;

namespace {

BatchResult scored_batch(const std::string& id, double estimate, double reference) {
  BatchResult result;
  result.batch_id = id;
  result.estimate = estimate;
  result.has_reference = true;
  result.reference = reference;
  result.abs_error = std::abs(estimate - reference);
  result.lower = reference - 0.1;
  result.upper = reference + 0.1;
  result.covered = true;
  return result;
}

}  // namespace

TEST(MetricsTest, KendallPerfectAndReversed) {
  std::vector<BatchResult> perfect = {
      scored_batch("A", 0.9, 0.88),
      scored_batch("B", 0.6, 0.61),
      scored_batch("C", 0.3, 0.29),
      scored_batch("D", 0.1, 0.12),
  };
  EXPECT_NEAR(kendall_tau_b(perfect), 1.0, 1e-12);

  std::vector<BatchResult> reversed = perfect;
  for (BatchResult& result : reversed) result.estimate = 1.0 - result.estimate;
  EXPECT_NEAR(kendall_tau_b(reversed), -1.0, 1e-12);
}

TEST(MetricsTest, EvaluationReportsMaeAndCoverage) {
  std::vector<BatchResult> results = {
      scored_batch("A", 0.80, 0.82),
      scored_batch("B", 0.40, 0.38),
  };
  results[1].covered = false;
  EvaluationReport report = evaluate_against_references(results);
  EXPECT_EQ(report.compared_batches, 2);
  EXPECT_NEAR(report.mae, 0.02, 1e-12);
  EXPECT_NEAR(report.coverage, 0.5, 1e-12);
  EXPECT_GT(report.kendall_tau_b, 0.9);
}
