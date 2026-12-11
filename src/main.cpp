#include "acoustic/engine.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace acoustic;

namespace {

void printUsage(std::ostream& out) {
  out << R"USAGE(acoustic_archive — 声学片段留存与复核组件

用法:
  acoustic_archive run --segments <片段元数据> --archive <全量状态占比> \
                       [--out <输出目录>] [--capacity 4000] \
                       [--window-seconds 1800] [--bins 8] \
                       [--duration-classes 12] [--duration-unit auto|s|ms|us] \
                       [--anomaly-state <状态名>]... \
                       [--queries <查询文件>] [--query "<设备> <开始时间> <结束时间>"]... \
                       [--strict]

  acoustic_archive query --retention <retention.tsv> --device <设备编号> \
                         --start <时间> --end <时间> [--output <文件>]

时间支持 Unix 秒/毫秒或 YYYY-MM-DD HH:MM:SS。查询文件每行: 设备,开始时间,结束时间。
run 会写出 retention.txt、retention.tsv、decisions.tsv、composition.csv、
drift.csv、periods.csv、anomaly.csv、query_results.tsv、metrics.json 和 run_report.txt。
)USAGE";
}

std::string nextArgument(const std::vector<std::string>& args, size_t& index,
                         const std::string& option) {
  if (index + 1 >= args.size()) {
    throw std::runtime_error("缺少选项 " + option + " 的参数");
  }
  return args[++index];
}

QuerySpec parseQueryTriple(const std::string& text) {
  QuerySpec query;
  std::vector<std::string> fields = splitLineFields(text);
  if (fields.size() < 3) {
    throw std::runtime_error("查询必须包含 设备 开始时间 结束时间 三个字段: " + text);
  }
  query.device = trimCopy(fields[0]);
  query.startText = trimCopy(fields[1]);
  query.endText = trimCopy(fields[2]);
  TimeParse start = parseQueryTime(query.startText);
  TimeParse end = parseQueryTime(query.endText);
  if (!start.ok || !end.ok) throw std::runtime_error("查询时间无法解析: " + text);
  query.start = start.seconds;
  query.end = end.seconds;
  query.valid = true;
  return query;
}

int runCommand(const std::vector<std::string>& args) {
  Options options;
  bool strict = false;
  std::vector<std::string> positionals;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "--help" || arg == "-h") {
      printUsage(std::cout);
      return 0;
    } else if (arg == "--segments" || arg == "--input" || arg == "--segments-path") {
      options.segmentsPath = nextArgument(args, i, arg);
    } else if (arg == "--archive" || arg == "--reference" || arg == "--archive-path") {
      options.archivePath = nextArgument(args, i, arg);
    } else if (arg == "--out" || arg == "--output-dir" || arg == "--output") {
      options.outputDir = nextArgument(args, i, arg);
    } else if (arg == "--capacity") {
      options.capacity = static_cast<uint64_t>(std::stoull(nextArgument(args, i, arg)));
    } else if (arg == "--window-seconds") {
      options.windowSeconds = std::stod(nextArgument(args, i, arg));
    } else if (arg == "--bins") {
      options.binCount = std::stoi(nextArgument(args, i, arg));
    } else if (arg == "--duration-classes") {
      options.durationClassCount = std::stoi(nextArgument(args, i, arg));
    } else if (arg == "--duration-unit") {
      options.durationUnit = nextArgument(args, i, arg);
    } else if (arg == "--seed") {
      options.seed = std::stoull(nextArgument(args, i, arg));
    } else if (arg == "--anomaly-state") {
      options.anomalyStates.push_back(nextArgument(args, i, arg));
    } else if (arg == "--queries" || arg == "--query-file") {
      options.queriesPath = nextArgument(args, i, arg);
    } else if (arg == "--query") {
      options.queries.push_back(parseQueryTriple(nextArgument(args, i, arg)));
    } else if (arg == "--strict") {
      strict = true;
    } else if (arg.rfind("--", 0) == 0) {
      throw std::runtime_error("未知选项: " + arg);
    } else {
      positionals.push_back(arg);
    }
  }

  if (options.segmentsPath.empty() && positionals.size() >= 1) {
    options.segmentsPath = positionals[0];
  }
  if (options.archivePath.empty() && positionals.size() >= 2) {
    options.archivePath = positionals[1];
  }
  if (options.outputDir == "acoustic-output" && positionals.size() >= 3) {
    options.outputDir = positionals[2];
  }
  if (options.segmentsPath.empty() || options.archivePath.empty()) {
    printUsage(std::cerr);
    std::cerr << "\n错误: 必须提供 --segments 与 --archive。\n";
    return 2;
  }

  PipelineOutput result = runPipeline(options);
  if (!result.report.ok) {
    std::cerr << "运行失败: " << result.report.error << '\n';
    return 1;
  }
  if (strict && !result.report.overallPass) {
    std::cerr << "严格验收未通过，详见 " << options.outputDir << "/metrics.json\n";
    return 3;
  }
  return 0;
}

int queryCommand(const std::vector<std::string>& args) {
  std::string retentionPath;
  QuerySpec query;
  std::string outputPath;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "--help" || arg == "-h") {
      std::cout << "用法: acoustic_archive query --retention retention.tsv "
                   "--device DEV --start T --end T [--output file]\n";
      return 0;
    } else if (arg == "--retention" || arg == "--file") {
      retentionPath = nextArgument(args, i, arg);
    } else if (arg == "--device") {
      query.device = nextArgument(args, i, arg);
    } else if (arg == "--start") {
      query.startText = nextArgument(args, i, arg);
      TimeParse time = parseQueryTime(query.startText);
      if (!time.ok) throw std::runtime_error("无法解析 --start: " + query.startText);
      query.start = time.seconds;
    } else if (arg == "--end") {
      query.endText = nextArgument(args, i, arg);
      TimeParse time = parseQueryTime(query.endText);
      if (!time.ok) throw std::runtime_error("无法解析 --end: " + query.endText);
      query.end = time.seconds;
    } else if (arg == "--query") {
      query = parseQueryTriple(nextArgument(args, i, arg));
    } else if (arg == "--output") {
      outputPath = nextArgument(args, i, arg);
    } else if (arg.rfind("--", 0) == 0) {
      throw std::runtime_error("未知选项: " + arg);
    }
  }
  if (retentionPath.empty() || query.device.empty() ||
      query.startText.empty() || query.endText.empty()) {
    std::cerr << "错误: query 需要 --retention、--device、--start、--end。\n";
    return 2;
  }
  query.valid = true;
  std::vector<Record> retention = loadRetentionTsv(retentionPath);
  std::vector<Record> hits = answerQuery(retention, query);

  std::ostringstream output;
  output << "segment_id\tdevice_id\tstate\tduration\tentry_time\tline_no\n";
  for (const Record& hit : hits) {
    output << hit.id << '\t' << hit.device << '\t' << hit.state << '\t'
           << formatNumber(hit.duration, 12) << '\t'
           << formatTime(hit.time) << '\t' << hit.line << '\n';
  }
  if (outputPath.empty()) {
    std::cout << output.str();
  } else {
    std::ofstream file(outputPath, std::ios::binary | std::ios::trunc);
    if (!file) throw std::runtime_error("无法写入查询结果: " + outputPath);
    file << output.str();
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    std::vector<std::string> arguments;
    for (int i = 1; i < argc; ++i) arguments.emplace_back(argv[i]);
    if (arguments.empty() || arguments[0] == "--help" || arguments[0] == "-h" ||
        arguments[0] == "help") {
      printUsage(std::cout);
      return arguments.empty() ? 2 : 0;
    }
    if (arguments[0] == "query") {
      return queryCommand(std::vector<std::string>(arguments.begin() + 1, arguments.end()));
    }
    if (arguments[0] == "run") {
      return runCommand(std::vector<std::string>(arguments.begin() + 1, arguments.end()));
    }
    return runCommand(arguments);
  } catch (const std::exception& error) {
    std::cerr << "错误: " << error.what() << '\n';
    return 1;
  }
}
