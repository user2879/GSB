#include "pigment/core.hpp"

#include <cmath>
#include <iostream>
#include <string>
#include <unordered_set>
#include <vector>

using pigment::core::BatchInput;
using pigment::core::Options;
using pigment::core::Record;
using pigment::core::evaluateBatch;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      ++g_failures;                                                          \
      std::cerr << "CHECK failed: " << #cond << " at " << __FILE__ << ":"    \
                << __LINE__ << "\n";                                         \
    }                                                                        \
  } while (0)

static bool nearLd(long double a, long double b, long double tol = 1e-12L) {
  return std::fabs(a - b) <= tol;
}

static Record makeRecord(const std::string& id, std::vector<double> p, int label,
                         long double weight = 1.0L) {
  Record r;
  r.sample_id = id;
  r.probs = std::move(p);
  r.label = label;
  r.weight = weight;
  r.weight_present = true;
  return r;
}

static BatchInput makeBatch(std::string id, int order,
                            std::vector<std::string> cats,
                            std::vector<Record> records) {
  BatchInput b;
  b.batch_id = std::move(id);
  b.order = order;
  b.categories = std::move(cats);
  b.records = std::move(records);
  return b;
}

static void testHandComputedBrier() {
  BatchInput b = makeBatch("B-hand", 1, {"a", "b"},
                            {makeRecord("s1", {1.0, 0.0}, 0, 1.0L),
                             makeRecord("s2", {0.5, 0.5}, 0, 1.0L)});
  auto r = evaluateBatch(b, Options{});
  CHECK(r.batch_evaluable);
  CHECK(nearLd(r.brier_score, 0.25L, 1e-18L));
  CHECK(nearLd(r.quality_score, 0.875L, 1e-18L));
  CHECK(r.category_results.size() == 2);
  CHECK(r.category_results[0].evaluable);
  CHECK(r.category_results[0].support_count == 2);
  CHECK(nearLd(r.category_results[0].brier, 0.125L, 1e-18L));
  CHECK(nearLd(r.category_results[0].calibration_bias, -0.25L, 1e-18L));
  CHECK(r.category_results[1].support_count == 0);
  CHECK(!r.category_results[1].evaluable);
  CHECK(r.category_results[1].reason == "support_zero");
  CHECK(r.status == "review");
}

static void testSupportOneAndZeroWeightCounting() {
  BatchInput b = makeBatch("B-sparse", 2, {"a", "b", "c"},
                            {makeRecord("z", {1.0, 0.0, 0.0}, 0, 0.0L),
                             makeRecord("x", {0.8, 0.1, 0.1}, 0, 1.0L),
                             makeRecord("y", {0.1, 0.8, 0.1}, 1, 1.0L),
                             makeRecord("w", {0.2, 0.2, 0.6}, 2, 1.0L)});
  auto r = evaluateBatch(b, Options{});
  CHECK(r.record_count == 4);
  CHECK(r.zero_weight_record_count == 1);
  CHECK(r.positive_weight_record_count == 3);
  CHECK(r.category_results[1].support_count == 1);
  CHECK(!r.category_results[1].evaluable);
  CHECK(r.category_results[1].reason == "support_one");
  CHECK(r.category_results[0].support_count == 2);
  CHECK(r.category_results[0].evaluable);
  CHECK(r.weight_sum > 2.99L && r.weight_sum < 3.01L);
  CHECK(std::isfinite(r.brier_score));
}

static void testWeightScaleInvariance() {
  BatchInput b = makeBatch("B-scale", 3, {"a", "b", "c", "d"},
                            {makeRecord("s1", {0.7, 0.1, 0.1, 0.1}, 0, 1.5L),
                             makeRecord("s2", {0.1, 0.6, 0.2, 0.1}, 1, 2.0L),
                             makeRecord("s3", {0.2, 0.2, 0.5, 0.1}, 2, 0.25L),
                             makeRecord("s4", {0.1, 0.1, 0.1, 0.7}, 3, 1e-20L)});
  Options base;
  auto r0 = evaluateBatch(b, base);
  for (long double scale : {1e-6L, 1e-3L, 0.5L, 1.0L, 2.0L, 1e3L, 1e6L}) {
    Options opt;
    opt.weight_scale = scale;
    auto rs = evaluateBatch(b, opt);
    CHECK(nearLd(rs.brier_score, r0.brier_score, 1e-12L));
    CHECK(nearLd(rs.quality_score, r0.quality_score, 1e-12L));
    for (size_t k = 0; k < r0.category_results.size(); ++k) {
      const auto& c0 = r0.category_results[k];
      const auto& cs = rs.category_results[k];
      if (c0.evaluable) {
        CHECK(nearLd(cs.calibration_bias, c0.calibration_bias, 1e-12L));
        CHECK(nearLd(cs.interval_low, c0.interval_low, 1e-12L));
        CHECK(nearLd(cs.interval_high, c0.interval_high, 1e-12L));
      }
    }
    for (size_t i = 0; i < r0.merges.size(); ++i) {
      CHECK(nearLd(rs.merges[i].merged_brier, r0.merges[i].merged_brier, 1e-12L));
      CHECK(rs.merges[i].within_bounds);
    }
  }
}

static void testConstantAndExtremeFinite() {
  std::vector<double> constant = {0.5, 0.3, 0.2};
  std::vector<Record> records;
  int labels[] = {0, 0, 1, 1, 2, 2};
  for (int i = 0; i < 6; ++i) {
    records.push_back(makeRecord("c" + std::to_string(i), constant, labels[i], 1.0L));
  }
  records.push_back(makeRecord("ext1", {1.0, 0.0, 0.0}, 1, 1.0L));
  records.push_back(makeRecord("ext2", {0.0, 0.0, 1.0}, 0, 1.0L));
  BatchInput b = makeBatch("B-constant", 4, {"a", "b", "c"}, std::move(records));
  auto r = evaluateBatch(b, Options{});
  CHECK(r.probability_constant == false); // extreme vectors break constancy
  CHECK(r.extreme_probability_records == 2);
  CHECK(std::isfinite(r.brier_score) && r.brier_score >= 0 && r.brier_score <= 2);
  for (const auto& c : r.category_results) {
    if (c.evaluable) {
      CHECK(c.interval_low >= -1.0L && c.interval_high <= 1.0L);
      CHECK(c.calibration_bias >= -1.0L && c.calibration_bias <= 1.0L);
      CHECK(std::isfinite(c.interval_low) && std::isfinite(c.interval_high));
    }
  }

  std::vector<Record> constantOnly;
  for (int i = 0; i < 6; ++i) {
    constantOnly.push_back(makeRecord("k" + std::to_string(i), constant, labels[i], 1.0L));
  }
  BatchInput b2 = makeBatch("B-constant-only", 5, {"a", "b", "c"},
                            std::move(constantOnly));
  auto r2 = evaluateBatch(b2, Options{});
  CHECK(r2.probability_constant);
  CHECK(r2.discrimination == "indistinguishable");
  CHECK(r2.status == "review");
  CHECK(std::isfinite(r2.brier_score));
  for (const auto& c : r2.category_results) {
    CHECK(c.evaluable);
    CHECK(c.interval_low >= -1.0L - 1e-15L);
    CHECK(c.interval_high <= 1.0L + 1e-15L);
  }
  for (const auto& m : r2.merges) {
    CHECK(m.within_bounds);
    CHECK(!m.violation);
    CHECK(m.merged_pair_quality >= m.weighted_bound_low - 1e-12L);
    CHECK(m.merged_pair_quality <= 1.0L + 1e-12L);
  }
}

static void testMergeBoundCrossingIndividualScores() {
  // Constant probabilities make merged pair quality exceed both individual
  // conditional scores; the weighted-average lower bound must still hold.
  BatchInput b = makeBatch("B-merge", 6, {"a", "b", "c"},
                            {makeRecord("m0", {0.4, 0.4, 0.2}, 0, 1.0L),
                             makeRecord("m1", {0.4, 0.4, 0.2}, 0, 1.0L),
                             makeRecord("m2", {0.4, 0.4, 0.2}, 1, 1.0L),
                             makeRecord("m3", {0.4, 0.4, 0.2}, 1, 1.0L),
                             makeRecord("m4", {0.4, 0.4, 0.2}, 2, 1.0L),
                             makeRecord("m5", {0.4, 0.4, 0.2}, 2, 1.0L)});
  auto r = evaluateBatch(b, Options{});
  CHECK(r.merges.size() == 3);
  const auto& ab = r.merges[0];
  CHECK(ab.a == 0 && ab.b == 1);
  CHECK(ab.merged_pair_quality > ab.pair_score_a);
  CHECK(ab.merged_pair_quality > ab.pair_score_b);
  CHECK(ab.within_bounds);
  CHECK(nearLd(ab.weighted_bound_low, (ab.pair_score_a + ab.pair_score_b) / 2.0L,
               1e-18L));
  // Direct merged Brier recomputation for pair (0,1).
  long double direct = 0.0L;
  for (const auto& rec : b.records) {
    long double q = rec.probs[0] + rec.probs[1];
    int z = (rec.label == 0 || rec.label == 1) ? 1 : 0;
    long double term = (q - z) * (q - z);
    for (int k = 2; k < 3; ++k) {
      long double yk = (rec.label == k) ? 1.0L : 0.0L;
      long double d = static_cast<long double>(rec.probs[k]) - yk;
      term += d * d;
    }
    direct += term;
  }
  CHECK(nearLd(ab.merged_brier, direct / static_cast<long double>(b.records.size()),
               1e-15L));
  CHECK(ab.unchanged_indices.size() == 1 && ab.unchanged_indices[0] == 2);
}

static void testDuplicatesAndCrossBatchIds() {
  std::unordered_set<std::string> seen;
  Options opt;
  opt.seen_sample_ids = &seen;

  BatchInput b1 = makeBatch("B-dup1", 7, {"a", "b"},
                            {makeRecord("DUP", {0.9, 0.1}, 0, 1.0L),
                             makeRecord("DUP", {0.9, 0.1}, 0, 1.0L),
                             makeRecord("ONLY1", {0.2, 0.8}, 1, 1.0L)});
  auto r1 = evaluateBatch(b1, opt);
  CHECK(r1.record_count == 3);
  CHECK(r1.effective_sample_count == 2);
  CHECK(r1.duplicate_entry_count == 1);
  CHECK(r1.exact_duplicate_entry_count == 1);
  CHECK(r1.cross_batch_repeated_record_count == 0);

  BatchInput b2 = makeBatch("B-dup2", 8, {"a", "b"},
                            {makeRecord("DUP", {0.3, 0.7}, 1, 1.0L),
                             makeRecord("NEW2", {0.5, 0.5}, 0, 1.0L)});
  auto r2 = evaluateBatch(b2, opt);
  CHECK(r2.cross_batch_repeated_record_count == 1);
  CHECK(r2.cross_batch_repeated_unique_id_count == 1);
  CHECK(seen.size() == 3);
}

static void testAllZeroWeightsUndeterminable() {
  BatchInput b = makeBatch("B-zero-w", 9, {"a", "b"},
                            {makeRecord("z1", {1.0, 0.0}, 0, 0.0L),
                             makeRecord("z2", {0.0, 1.0}, 1, 0.0L)});
  auto r = evaluateBatch(b, Options{});
  CHECK(!r.batch_evaluable);
  CHECK(r.status == "undeterminable");
  CHECK(r.reasons.size() >= 1);
  CHECK(r.record_count == 2);
  CHECK(r.zero_weight_record_count == 2);
}

int main() {
  testHandComputedBrier();
  testSupportOneAndZeroWeightCounting();
  testWeightScaleInvariance();
  testConstantAndExtremeFinite();
  testMergeBoundCrossingIndividualScores();
  testDuplicatesAndCrossBatchIds();
  testAllZeroWeightsUndeterminable();
  std::cout << "pigment_tests: " << g_checks << " checks, " << g_failures
            << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
