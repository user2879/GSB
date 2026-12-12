#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "engine.h"
#include "expected.h"
#include "format.h"
#include "generator.h"

using namespace ws;

namespace {

std::string tmp_path(const std::string& name) {
  return ::testing::TempDir() + "/" + name;
}

struct Fixture {
  std::string batch = tmp_path("fx_batch.wsb");
  std::string expected = tmp_path("fx_expected.csv");
  ~Fixture() {
    std::remove(batch.c_str());
    std::remove(expected.c_str());
  }
};

uint64_t verify(const std::string& batch, const std::string& expected,
                RunStats* st = nullptr) {
  Summary s = summarize(batch, EngineOptions{}, st);
  auto exp = load_expected(expected);
  std::ostringstream os;
  uint64_t m = compare_summary(s, exp, os);
  if (m != 0) ADD_FAILURE() << "mismatches: " << os.str();
  return m;
}

}  // namespace

// 乱序 + 空值 + 截断 + 重复送样 + 单位归一 + 无关列: 与独立清单零不一致。
TEST(Engine, NormalBatchMatchesIndependentExpected) {
  Fixture fx;
  GenOptions opt;
  opt.rows = 300000;
  opt.extra_cols = 3;
  opt.seed = 7;
  generate_batch(opt, fx.batch, fx.expected);
  EXPECT_EQ(verify(fx.batch, fx.expected), 0u);
}

// 整列全空: 不产生数值型均值, 组仍出现。
TEST(Engine, AllNullBatch) {
  Fixture fx;
  GenOptions opt;
  opt.rows = 50000;
  opt.scenario = "all-null";
  generate_batch(opt, fx.batch, fx.expected);
  EXPECT_EQ(verify(fx.batch, fx.expected), 0u);
  Summary s = summarize(fx.batch, EngineOptions{}, nullptr);
  ASSERT_FALSE(s.groups.empty());
  for (const auto& kv : s.groups) {
    EXPECT_FALSE(kv.second.has_value);
    EXPECT_EQ(kv.second.valid_count, 0u);
    EXPECT_GT(kv.second.null_count, 0u);
  }
}

// 仅一行: 有效计数 1, 极值等于该值。
TEST(Engine, SingleRowBatch) {
  Fixture fx;
  GenOptions opt;
  opt.scenario = "single-row";
  opt.null_ratio = 0.0;
  opt.trunc_ratio = 0.0;
  opt.dup_ratio = 0.0;
  generate_batch(opt, fx.batch, fx.expected);
  EXPECT_EQ(verify(fx.batch, fx.expected), 0u);
  Summary s = summarize(fx.batch, EngineOptions{}, nullptr);
  ASSERT_EQ(s.groups.size(), 1u);
  const GroupStats& g = s.groups[0].second;
  EXPECT_EQ(g.valid_count, 1u);
  EXPECT_TRUE(g.has_value);
  EXPECT_DOUBLE_EQ(g.min, g.max);
  EXPECT_DOUBLE_EQ(g.min, g.sum);
}

// 全部组仅含一条截断记录: 零有效计数 + 截断计数, 不省略组。
TEST(Engine, AllTruncatedBatch) {
  Fixture fx;
  GenOptions opt;
  opt.indicators = 8;
  opt.points = 30;
  opt.scenario = "all-trunc";
  generate_batch(opt, fx.batch, fx.expected);
  EXPECT_EQ(verify(fx.batch, fx.expected), 0u);
  Summary s = summarize(fx.batch, EngineOptions{}, nullptr);
  EXPECT_EQ(s.groups.size(), 8u * 30u);
  for (const auto& kv : s.groups) {
    EXPECT_EQ(kv.second.valid_count, 0u);
    EXPECT_EQ(kv.second.trunc_count, 1u);
    EXPECT_FALSE(kv.second.has_value);
  }
}

// 手工构造: 重复送样按 (采样点, 时刻) 归并只计一次; 空值/截断不进数值统计。
TEST(Engine, ManualBatchSemantics) {
  const uint64_t n = 6;
  std::vector<uint32_t> point = {1, 1, 1, 1, 1, 2};
  std::vector<uint32_t> ts = {10, 10, 11, 12, 13, 10};
  std::vector<uint32_t> indicator = {5, 5, 5, 5, 5, 5};
  std::vector<double> value = {2.0, 999.0, 4.0, 8.0, 16.0, 3.0};
  std::vector<uint8_t> nullf = {0, 0, 0, 1, 0, 0};
  std::vector<uint8_t> truncf = {0, 0, 0, 0, 1, 0};
  std::vector<double> scale = {2.0, 2.0, 2.0, 2.0, 2.0, 1.0};
  std::string path = tmp_path("manual.wsb");
  {
    std::vector<Column> cols = {
        {"point", ColType::U32, point.data()},
        {"ts", ColType::U32, ts.data()},
        {"indicator", ColType::U32, indicator.data()},
        {"value", ColType::F64, value.data()},
        {"null", ColType::U8, nullf.data()},
        {"trunc", ColType::U8, truncf.data()},
        {"scale", ColType::F64, scale.data()},
    };
    BatchWriter w(path, cols, n);
  }
  Summary s = summarize(path, EngineOptions{}, nullptr);
  ASSERT_EQ(s.groups.size(), 2u);
  const GroupStats* g1 = s.find(5, 1);
  ASSERT_NE(g1, nullptr);
  // (1,10) 首条 value=2 生效, 第二条 999 归并; ts=12 空值; ts=13 截断。
  EXPECT_EQ(g1->valid_count, 2u);
  EXPECT_EQ(g1->dup_count, 1u);
  EXPECT_EQ(g1->null_count, 1u);
  EXPECT_EQ(g1->trunc_count, 1u);
  EXPECT_DOUBLE_EQ(g1->sum, 2.0 * 2.0 + 4.0 * 2.0);  // 归一后
  EXPECT_DOUBLE_EQ(g1->min, 4.0);
  EXPECT_DOUBLE_EQ(g1->max, 8.0);
  const GroupStats* g2 = s.find(5, 2);
  ASSERT_NE(g2, nullptr);
  EXPECT_EQ(g2->valid_count, 1u);
  EXPECT_DOUBLE_EQ(g2->min, 3.0);
  std::remove(path.c_str());
}

// 单组查询: 化验员可按 (指标, 采样点) 定位。
TEST(Engine, QuerySingleGroup) {
  Fixture fx;
  GenOptions opt;
  opt.rows = 100000;
  opt.seed = 11;
  generate_batch(opt, fx.batch, fx.expected);
  Summary s = summarize(fx.batch, EngineOptions{}, nullptr);
  ASSERT_FALSE(s.groups.empty());
  uint32_t ind = static_cast<uint32_t>(s.groups[0].first >> 32);
  uint32_t pt = static_cast<uint32_t>(s.groups[0].first & 0xFFFFFFFFu);
  const GroupStats* g = s.find(ind, pt);
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(s.find(ind, 0xFFFFu), nullptr);
}

// 期望清单被篡改时, 不一致分组数 > 0。
TEST(Engine, DetectsTamperedExpected) {
  Fixture fx;
  GenOptions opt;
  opt.rows = 50000;
  generate_batch(opt, fx.batch, fx.expected);
  auto exp = load_expected(fx.expected);
  ASSERT_FALSE(exp.empty());
  exp[0].valid_count += 1;
  std::string tampered = tmp_path("tampered.csv");
  {
    Summary s;
    for (const auto& e : exp) {
      GroupStats gs;
      gs.valid_count = e.valid_count;
      gs.null_count = e.null_count;
      gs.trunc_count = e.trunc_count;
      gs.has_value = e.has_value;
      gs.sum = e.sum;
      gs.min = e.min;
      gs.max = e.max;
      s.groups.emplace_back(make_group_key(e.indicator, e.point), gs);
    }
    std::ofstream os(tampered);
    write_summary_csv(s, os);
  }
  Summary s = summarize(fx.batch, EngineOptions{}, nullptr);
  std::ostringstream os;
  EXPECT_EQ(compare_summary(s, load_expected(tampered), os), 1u);
  std::remove(tampered.c_str());
}

// 性能冒烟: 200 万行整批处理, 校验吞吐与峰值内存组合。
TEST(Engine, PerfSmokeTwoMillionRows) {
  Fixture fx;
  GenOptions opt;
  opt.rows = 2000000;
  opt.extra_cols = 2;
  opt.seed = 99;
  generate_batch(opt, fx.batch, fx.expected);
  RunStats st;
  EXPECT_EQ(verify(fx.batch, fx.expected, &st), 0u);
  double mrows = st.rows_per_sec / 1e6;
  double mib = st.peak_rss_kib / 1024.0;
  std::printf("perf: %.2f M rows/s, peak RSS %.1f MiB\n", mrows, mib);
  bool combo_a = mrows >= 2.5 && mib <= 384.0;
  bool combo_b = mib <= 192.0 && mrows >= 1.2;
  bool combo_c = mrows >= 5.0 && mib <= 640.0;
  EXPECT_TRUE(combo_a || combo_b || combo_c)
      << "no perf combo satisfied: " << mrows << " M rows/s, " << mib << " MiB";
}
