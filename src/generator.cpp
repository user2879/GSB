#include "generator.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <tuple>
#include <vector>

#include "format.h"

namespace ws {

namespace {

// 独立核定用的直观累加器 (刻意不复用引擎代码)。
struct SimpleStats {
  uint64_t valid_count = 0;
  uint64_t null_count = 0;
  uint64_t trunc_count = 0;
  double sum = 0.0;
  double min = 0.0;
  double max = 0.0;
  bool has_value = false;
};

// 单位换算系数: 部分指标下不同采样点口径不一致, 需归一。
double scale_for(uint32_t indicator, uint32_t point) {
  if (indicator % 5 == 1) {
    static const double kScales[3] = {0.001, 1.0, 1000.0};
    return kScales[point % 3];
  }
  return 1.0;
}

}  // namespace

void generate_batch(const GenOptions& opt, const std::string& batch_path,
                    const std::string& expected_path) {
  std::mt19937_64 rng(opt.seed);
  std::uniform_real_distribution<double> value_dist(0.0, 1000.0);
  std::uniform_real_distribution<double> prob(0.0, 1.0);

  uint64_t n = opt.rows;
  if (opt.scenario == "single-row") n = 1;
  if (opt.scenario == "all-trunc")
    n = static_cast<uint64_t>(opt.indicators) * opt.points;

  std::vector<uint32_t> point(n), ts(n), indicator(n);
  std::vector<double> value(n), scale(n);
  std::vector<uint8_t> nullf(n, 0), truncf(n, 0);
  std::vector<std::vector<uint32_t>> extras(
      opt.extra_cols, std::vector<uint32_t>(n));

  std::uniform_int_distribution<uint32_t> ind_dist(0, opt.indicators - 1);
  std::uniform_int_distribution<uint32_t> pt_dist(0, opt.points - 1);
  std::uniform_int_distribution<uint32_t> ts_dist(0, opt.ts_range - 1);

  // 已发出的 (indicator, point, ts) 键, 供重复送样复用。
  std::vector<std::tuple<uint32_t, uint32_t, uint32_t>> emitted;
  emitted.reserve(n);

  for (uint64_t i = 0; i < n; ++i) {
    uint32_t ind, pt, t;
    if (opt.scenario == "all-trunc") {
      ind = static_cast<uint32_t>(i / opt.points);
      pt = static_cast<uint32_t>(i % opt.points);
      t = 0;
    } else if (!emitted.empty() && prob(rng) < opt.dup_ratio) {
      std::uniform_int_distribution<uint64_t> pick(0, emitted.size() - 1);
      auto [e_ind, e_pt, e_ts] = emitted[pick(rng)];
      ind = e_ind;
      pt = e_pt;
      t = e_ts;
    } else {
      ind = ind_dist(rng);
      pt = pt_dist(rng);
      t = ts_dist(rng);
    }
    indicator[i] = ind;
    point[i] = pt;
    ts[i] = t;
    value[i] = value_dist(rng);
    scale[i] = scale_for(ind, pt);
    if (opt.scenario == "all-null") {
      nullf[i] = 1;
    } else if (opt.scenario == "all-trunc") {
      truncf[i] = 1;
    } else {
      double r = prob(rng);
      if (r < opt.null_ratio)
        nullf[i] = 1;
      else if (r < opt.null_ratio + opt.trunc_ratio)
        truncf[i] = 1;
    }
    for (uint32_t e = 0; e < opt.extra_cols; ++e)
      extras[e][i] = static_cast<uint32_t>(rng());
    emitted.emplace_back(ind, pt, t);
  }

  // ---- 独立核定: 按记录到达顺序直接归约 ----
  std::map<std::pair<uint32_t, uint32_t>, SimpleStats> agg;
  std::set<std::tuple<uint32_t, uint32_t, uint32_t>> seen;
  for (uint64_t i = 0; i < n; ++i) {
    auto key = std::make_pair(indicator[i], point[i]);
    SimpleStats& g = agg[key];
    auto dkey = std::make_tuple(indicator[i], point[i], ts[i]);
    if (!seen.insert(dkey).second) continue;  // 重复送样归并
    if (nullf[i]) {
      ++g.null_count;
      continue;
    }
    if (truncf[i]) {
      ++g.trunc_count;
      continue;
    }
    double v = value[i] * scale[i];  // 归一到统一口径
    if (!g.has_value) {
      g.min = g.max = v;
      g.has_value = true;
    } else {
      g.min = std::min(g.min, v);
      g.max = std::max(g.max, v);
    }
    g.sum += v;
    ++g.valid_count;
  }

  // ---- 写列式批次文件 ----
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
    for (uint32_t e = 0; e < opt.extra_cols; ++e)
      cols.push_back({"extra" + std::to_string(e), ColType::U32,
                      extras[e].data()});
    BatchWriter writer(batch_path, cols, n);
  }

  // ---- 写期望清单 ----
  if (!expected_path.empty()) {
    std::vector<ExpectedGroup> exp;
    exp.reserve(agg.size());
    for (const auto& kv : agg) {
      ExpectedGroup g;
      g.indicator = kv.first.first;
      g.point = kv.first.second;
      g.valid_count = kv.second.valid_count;
      g.null_count = kv.second.null_count;
      g.trunc_count = kv.second.trunc_count;
      g.has_value = kv.second.has_value;
      g.sum = kv.second.sum;
      g.mean = kv.second.has_value
                   ? kv.second.sum / static_cast<double>(kv.second.valid_count)
                   : 0.0;
      g.min = kv.second.min;
      g.max = kv.second.max;
      exp.push_back(g);
    }
    Summary s;  // 复用 CSV 序列化, 保证 schema 一致
    for (const auto& g : exp) {
      GroupStats gs;
      gs.valid_count = g.valid_count;
      gs.null_count = g.null_count;
      gs.trunc_count = g.trunc_count;
      gs.has_value = g.has_value;
      gs.sum = g.sum;
      gs.min = g.min;
      gs.max = g.max;
      s.groups.emplace_back(make_group_key(g.indicator, g.point), gs);
    }
    std::ofstream os(expected_path);
    if (!os) throw std::runtime_error("cannot write expected list: " + expected_path);
    write_summary_csv(s, os);
  }
}

}  // namespace ws
