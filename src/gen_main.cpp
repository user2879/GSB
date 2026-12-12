#include <cstring>
#include <iostream>
#include <string>

#include "generator.h"

namespace {
void usage() {
  std::cerr <<
      "wsgen - 化验批次与独立核定期望清单生成器\n"
      "用法: wsgen --out batch.wsb --expected expected.csv [选项]\n"
      "  --rows N          行数 (默认 1000000)\n"
      "  --indicators N    指标编码数 (默认 50)\n"
      "  --points N        采样点数 (默认 500)\n"
      "  --ts-range N      采样时刻取值范围 (默认 1440)\n"
      "  --null-ratio R    空值占比 (默认 0.05)\n"
      "  --trunc-ratio R   截断占比 (默认 0.02)\n"
      "  --dup-ratio R     重复送样占比 (默认 0.10)\n"
      "  --extra-cols N    混入无关列数 (默认 0)\n"
      "  --seed S          随机种子 (默认 42)\n"
      "  --scenario S      normal|all-null|single-row|all-trunc\n";
}
}  // namespace

int main(int argc, char** argv) {
  ws::GenOptions opt;
  std::string out, expected;
  for (int i = 1; i + 1 < argc; i += 2) {
    std::string k = argv[i];
    std::string v = argv[i + 1];
    if (k == "--out") out = v;
    else if (k == "--expected") expected = v;
    else if (k == "--rows") opt.rows = std::stoull(v);
    else if (k == "--indicators") opt.indicators = std::stoul(v);
    else if (k == "--points") opt.points = std::stoul(v);
    else if (k == "--ts-range") opt.ts_range = std::stoul(v);
    else if (k == "--null-ratio") opt.null_ratio = std::stod(v);
    else if (k == "--trunc-ratio") opt.trunc_ratio = std::stod(v);
    else if (k == "--dup-ratio") opt.dup_ratio = std::stod(v);
    else if (k == "--extra-cols") opt.extra_cols = std::stoul(v);
    else if (k == "--seed") opt.seed = std::stoull(v);
    else if (k == "--scenario") opt.scenario = v;
    else {
      usage();
      return 2;
    }
  }
  if (out.empty()) {
    usage();
    return 2;
  }
  try {
    ws::generate_batch(opt, out, expected);
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << '\n';
    return 2;
  }
  std::cerr << "written: " << out << " rows="
            << (opt.scenario == "single-row" ? 1 : opt.rows) << '\n';
  return 0;
}
