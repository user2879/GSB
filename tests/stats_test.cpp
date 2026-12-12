#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#include "expected.h"
#include "stats.h"

using namespace ws;

TEST(GroupStats, AccumulatesMinMaxSumMean) {
  GroupStats g;
  g.add(3.0);
  g.add(1.5);
  g.add(4.5);
  EXPECT_EQ(g.valid_count, 3u);
  EXPECT_DOUBLE_EQ(g.sum, 9.0);
  EXPECT_DOUBLE_EQ(g.mean(), 3.0);
  EXPECT_DOUBLE_EQ(g.min, 1.5);
  EXPECT_DOUBLE_EQ(g.max, 4.5);
  EXPECT_TRUE(g.has_value);
}

TEST(GroupStats, EmptyGroupHasExplicitMissing) {
  GroupStats g;
  g.null_count = 5;
  EXPECT_FALSE(g.has_value);  // 均值/极值须呈现显式缺失, 而非 0
}

TEST(DedupSet, DetectsDuplicates) {
  DedupSet s(100);
  EXPECT_TRUE(s.insert(42));
  EXPECT_FALSE(s.insert(42));
  EXPECT_TRUE(s.insert(43));
  for (uint64_t i = 1000; i < 2000; ++i) EXPECT_TRUE(s.insert(i));
  for (uint64_t i = 1000; i < 2000; ++i) EXPECT_FALSE(s.insert(i));
}

TEST(DedupKey, PacksFields) {
  uint64_t k = make_dedup_key(7, 9, 12345);
  EXPECT_EQ(k >> 48, 7u);
  EXPECT_EQ((k >> 32) & 0xFFFFu, 9u);
  EXPECT_EQ(k & 0xFFFFFFFFu, 12345u);
}

static ExpectedGroup make_expected(uint32_t ind, uint32_t pt, uint64_t vc,
                                   uint64_t nc, uint64_t tc, bool hv,
                                   double sum, double min, double max) {
  ExpectedGroup e;
  e.indicator = ind;
  e.point = pt;
  e.valid_count = vc;
  e.null_count = nc;
  e.trunc_count = tc;
  e.has_value = hv;
  e.sum = sum;
  e.mean = hv ? sum / static_cast<double>(vc) : 0.0;
  e.min = min;
  e.max = max;
  return e;
}

TEST(CompareSummary, ZeroMismatchOnEqual) {
  Summary s;
  GroupStats g;
  g.add(2.0);
  g.add(4.0);
  g.null_count = 1;
  g.trunc_count = 1;
  s.groups.emplace_back(make_group_key(1, 2), g);
  std::vector<ExpectedGroup> exp = {make_expected(1, 2, 2, 1, 1, true, 6.0, 2.0, 4.0)};
  std::ostringstream os;
  EXPECT_EQ(compare_summary(s, exp, os), 0u);
}

TEST(CompareSummary, DetectsCountMismatch) {
  Summary s;
  GroupStats g;
  g.add(2.0);
  s.groups.emplace_back(make_group_key(1, 2), g);
  std::vector<ExpectedGroup> exp = {make_expected(1, 2, 2, 0, 0, true, 2.0, 2.0, 2.0)};
  std::ostringstream os;
  EXPECT_EQ(compare_summary(s, exp, os), 1u);
}

TEST(CompareSummary, DetectsMissingConclusionMismatch) {
  Summary s;  // 全空组: 显式缺失
  GroupStats g;
  g.null_count = 3;
  s.groups.emplace_back(make_group_key(1, 2), g);
  std::vector<ExpectedGroup> exp = {make_expected(1, 2, 0, 3, 0, false, 0, 0, 0)};
  std::ostringstream os;
  EXPECT_EQ(compare_summary(s, exp, os), 0u);

  exp[0].has_value = true;  // 期望有值而实际缺失 -> 不一致
  exp[0].valid_count = 0;
  std::ostringstream os2;
  EXPECT_EQ(compare_summary(s, exp, os2), 1u);
}

TEST(CompareSummary, DetectsMissingGroupBothWays) {
  Summary s;
  GroupStats g;
  g.add(1.0);
  s.groups.emplace_back(make_group_key(1, 1), g);
  std::vector<ExpectedGroup> exp = {make_expected(2, 2, 1, 0, 0, true, 1.0, 1.0, 1.0)};
  std::ostringstream os;
  EXPECT_EQ(compare_summary(s, exp, os), 2u);
}

TEST(ExpectedCsv, RoundTrip) {
  Summary s;
  GroupStats g;
  g.add(1.0 / 3.0);
  g.add(2.0 / 3.0);
  s.groups.emplace_back(make_group_key(3, 5), g);
  GroupStats empty;
  empty.null_count = 2;
  s.groups.emplace_back(make_group_key(4, 6), empty);
  std::sort(s.groups.begin(), s.groups.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

  std::ostringstream os;
  write_summary_csv(s, os);
  const std::string path = ::testing::TempDir() + "/expected_rt.csv";
  {
    std::ofstream f(path);
    f << os.str();
  }
  auto loaded = load_expected(path);
  ASSERT_EQ(loaded.size(), 2u);
  EXPECT_EQ(loaded[0].indicator, 3u);
  EXPECT_EQ(loaded[0].point, 5u);
  EXPECT_TRUE(loaded[0].has_value);
  EXPECT_DOUBLE_EQ(loaded[0].sum, 1.0);
  EXPECT_EQ(loaded[1].null_count, 2u);
  EXPECT_FALSE(loaded[1].has_value);

  std::ostringstream os2;
  EXPECT_EQ(compare_summary(s, loaded, os2), 0u);
}
