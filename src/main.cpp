#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "engine.h"
#include "expected.h"

namespace {

void usage() {
  std::cerr <<
      "wsstat - 污水化验站日报列式批次统计程序\n"
      "用法:\n"
      "  wsstat summarize <batch.wsb> [-o summary.csv]\n"
      "      流式归约批次, 输出逐 (指标,采样点) 统计摘要 CSV。\n"
      "  wsstat verify <batch.wsb> <expected.csv>\n"
      "      与化验室独立核定期望清单逐组比对, 报告不一致分组数。\n"
      "  wsstat query <batch.wsb> --indicator I --point P\n"
      "      查询单组统计及空值/截断/重复归并口径说明。\n"
      "  wsstat bench <batch.wsb>\n"
      "      输出整批墙钟吞吐与峰值常驻内存, 并判定性能组合。\n";
}

void print_run_stats(const ws::RunStats& st, std::ostream& os) {
  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "rows=%" PRIu64 "  wall=%.3fs  throughput=%.0f rows/s  "
                "peak_rss=%.1f MiB",
                st.rows, st.seconds, st.rows_per_sec,
                st.peak_rss_kib / 1024.0);
  os << buf << '\n';
}

// 性能组合判定 (满足其一即可):
//   A: 吞吐 >= 250万行/s 且 峰值RSS <= 384 MiB
//   B: 峰值RSS <= 192 MiB 且 吞吐 >= 120万行/s
//   C: 吞吐 >= 500万行/s 且 峰值RSS <= 640 MiB
bool check_perf_combos(const ws::RunStats& st, std::ostream& os) {
  double mrows = st.rows_per_sec / 1e6;
  double mib = st.peak_rss_kib / 1024.0;
  bool a = mrows >= 2.5 && mib <= 384.0;
  bool b = mib <= 192.0 && mrows >= 1.2;
  bool c = mrows >= 5.0 && mib <= 640.0;
  os << "combo A (>=2.5M rows/s, <=384 MiB): " << (a ? "PASS" : "fail") << '\n'
     << "combo B (<=192 MiB, >=1.2M rows/s): " << (b ? "PASS" : "fail") << '\n'
     << "combo C (>=5.0M rows/s, <=640 MiB): " << (c ? "PASS" : "fail") << '\n';
  return a || b || c;
}

int cmd_summarize(const std::string& batch, const std::string& out_path) {
  ws::RunStats st;
  ws::Summary s = ws::summarize(batch, ws::EngineOptions{}, &st);
  if (out_path.empty() || out_path == "-") {
    ws::write_summary_csv(s, std::cout);
  } else {
    std::ofstream os(out_path);
    if (!os) {
      std::cerr << "cannot open output: " << out_path << '\n';
      return 2;
    }
    ws::write_summary_csv(s, os);
  }
  print_run_stats(st, std::cerr);
  return 0;
}

int cmd_verify(const std::string& batch, const std::string& expected_path) {
  ws::RunStats st;
  ws::Summary s = ws::summarize(batch, ws::EngineOptions{}, &st);
  auto expected = ws::load_expected(expected_path);
  uint64_t mismatches = ws::compare_summary(s, expected, std::cout);
  std::cout << "groups=" << s.groups.size() << " expected=" << expected.size()
            << " mismatches=" << mismatches << '\n';
  print_run_stats(st, std::cout);
  check_perf_combos(st, std::cout);
  return mismatches == 0 ? 0 : 1;
}

int cmd_query(const std::string& batch, uint32_t indicator, uint32_t point) {
  ws::RunStats st;
  ws::Summary s = ws::summarize(batch, ws::EngineOptions{}, &st);
  const ws::GroupStats* g = s.find(indicator, point);
  if (!g) {
    std::cout << "group (indicator=" << indicator << ", point=" << point
              << ") 不在本批次摘要中。\n";
    return 1;
  }
  std::cout << "group indicator=" << indicator << " point=" << point << '\n'
            << "  valid_count=" << g->valid_count << '\n'
            << "  null_count=" << g->null_count << '\n'
            << "  trunc_count=" << g->trunc_count << '\n'
            << "  dup_merged=" << g->dup_count << '\n';
  if (g->has_value) {
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "  sum=%.17g\n  mean=%.17g\n  min=%.17g\n  max=%.17g\n",
                  g->sum, g->mean(), g->min, g->max);
    std::cout << buf;
  } else {
    std::cout << "  sum/mean/min/max=NA (组内无有效数值记录)\n";
  }
  std::cout <<
      "统计口径说明:\n"
      "  - 空值标志为真的记录仅计入 null_count, 不参与 sum/mean/min/max;\n"
      "  - 截断标记为真的记录仅计入 trunc_count, 不参与数值统计;\n"
      "  - 同一 (indicator, point, ts) 的重复送样仅首条生效, 其余计入 "
      "dup_merged;\n"
      "  - 数值进入统计前已按 scale 列归一到该指标统一口径: "
      "value_norm = value * scale;\n"
      "  - 组内全部为空值或截断时, mean/min/max 以 NA 显式缺失呈现。\n";
  print_run_stats(st, std::cerr);
  return 0;
}

int cmd_bench(const std::string& batch) {
  ws::RunStats st;
  ws::Summary s = ws::summarize(batch, ws::EngineOptions{}, &st);
  std::cout << "groups=" << s.groups.size() << '\n';
  print_run_stats(st, std::cout);
  return check_perf_combos(st, std::cout) ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    usage();
    return 2;
  }
  std::string cmd = argv[1];
  try {
    if (cmd == "summarize") {
      std::string out;
      for (int i = 3; i + 1 < argc; i += 2)
        if (std::strcmp(argv[i], "-o") == 0) out = argv[i + 1];
      return cmd_summarize(argv[2], out);
    }
    if (cmd == "verify") {
      if (argc < 4) {
        usage();
        return 2;
      }
      return cmd_verify(argv[2], argv[3]);
    }
    if (cmd == "query") {
      uint32_t indicator = 0, point = 0;
      bool have_i = false, have_p = false;
      for (int i = 3; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--indicator") == 0) {
          indicator = static_cast<uint32_t>(std::stoul(argv[i + 1]));
          have_i = true;
        } else if (std::strcmp(argv[i], "--point") == 0) {
          point = static_cast<uint32_t>(std::stoul(argv[i + 1]));
          have_p = true;
        }
      }
      if (!have_i || !have_p) {
        usage();
        return 2;
      }
      return cmd_query(argv[2], indicator, point);
    }
    if (cmd == "bench") {
      return cmd_bench(argv[2]);
    }
    usage();
    return 2;
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << '\n';
    return 2;
  }
}
