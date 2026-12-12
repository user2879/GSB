#include "gsb/generator.hpp"
#include "gsb/json.hpp"
#include "gsb/kernel.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

using Arguments = std::map<std::string, std::string>;

void usage(std::ostream& output) {
  output
      << "gsb - gridded stroke batch kernel\n\n"
      << "Usage:\n"
      << "  gsb run --stream FILE[,FILE...] --reference FILE --allowlist FILE\n"
      << "          (--out DIR | --records-out FILE --summary-out FILE)\n"
      << "          [--io-chunk BYTES] [--chunk-size BYTES]\n"
      << "          [--canvas WIDTHxHEIGHT]\n\n"
      << "  gsb generate --profile smoke|small|mid|max|mixed --out-dir DIR\n"
      << "               [--records N] [--target-bytes BYTES]\n"
      << "               [--seed N] [--canvas WIDTHxHEIGHT]\n"
      << "               [--chunk-bytes BYTES] [--tail-truncate]\n\n"
      << "Exit codes: 0 success, 2 usage, 3 data/validation, 4 I/O.\n";
}

bool parseArguments(int argc, char** argv, Arguments& arguments,
                    std::string& error) {
  for (int i = 2; i < argc; ++i) {
    std::string token = argv[i];
    if (token.rfind("--", 0) != 0) {
      error = "unexpected argument: " + token;
      return false;
    }
    token.erase(0, 2);
    if (token.empty()) {
      error = "empty option";
      return false;
    }
    std::string value;
    const size_t equals = token.find('=');
    if (equals != std::string::npos) {
      value = token.substr(equals + 1);
      token.resize(equals);
    } else if (token == "tail-truncate" || token == "help") {
      value = "true";
    } else {
      if (i + 1 >= argc) {
        error = "missing value for --" + token;
        return false;
      }
      value = argv[++i];
      if (value.rfind("--", 0) == 0) {
        error = "missing value for --" + token;
        return false;
      }
    }
    if (const auto existing = arguments.find(token); existing != arguments.end()) {
      if (token == "stream") {
        existing->second += "," + value;
        continue;
      }
      error = "duplicate option --" + token;
      return false;
    }
    arguments[token] = value;
  }
  return true;
}

bool parseU64(const Arguments& arguments, const std::string& key,
              uint64_t& value, std::string& error) {
  const auto it = arguments.find(key);
  if (it == arguments.end()) {
    return true;
  }
  errno = 0;
  char* end = nullptr;
  const unsigned long long parsed = std::strtoull(it->second.c_str(), &end, 10);
  if (errno != 0 || end == nullptr || *end != '\0' || it->second.empty()) {
    error = "--" + key + " must be an unsigned integer";
    return false;
  }
  value = static_cast<uint64_t>(parsed);
  return true;
}

bool parseCanvas(const Arguments& arguments, uint32_t& width, uint32_t& height,
                 std::string& error) {
  const auto it = arguments.find("canvas");
  if (it == arguments.end()) {
    return true;
  }
  const size_t x = it->second.find('x');
  if (x == std::string::npos) {
    error = "--canvas must be WIDTHxHEIGHT";
    return false;
  }
  uint64_t parsed_width = 0;
  uint64_t parsed_height = 0;
  Arguments split;
  split["width"] = it->second.substr(0, x);
  split["height"] = it->second.substr(x + 1);
  if (!parseU64(split, "width", parsed_width, error) ||
      !parseU64(split, "height", parsed_height, error) || parsed_width == 0 ||
      parsed_height == 0 || parsed_width > 4096 || parsed_height > 4096) {
    error = "--canvas must be positive WIDTHxHEIGHT no larger than 4096x4096";
    return false;
  }
  width = static_cast<uint32_t>(parsed_width);
  height = static_cast<uint32_t>(parsed_height);
  return true;
}

bool require(const Arguments& arguments, const std::string& key,
             std::string& value, std::string& error) {
  const auto it = arguments.find(key);
  if (it == arguments.end() || it->second.empty()) {
    error = "missing required --" + key;
    return false;
  }
  value = it->second;
  return true;
}

int runCommand(const Arguments& arguments) {
  std::string error;
  std::string stream_path;
  std::string reference_path;
  std::string allowlist_path;
  if (!require(arguments, "stream", stream_path, error) ||
      !require(arguments, "reference", reference_path, error) ||
      !require(arguments, "allowlist", allowlist_path, error)) {
    std::cerr << "gsb run: " << error << '\n';
    return 2;
  }

  std::vector<std::string> stream_paths;
  size_t segment_start = 0;
  while (segment_start <= stream_path.size()) {
    const size_t comma = stream_path.find(',', segment_start);
    const size_t segment_end =
        comma == std::string::npos ? stream_path.size() : comma;
    const std::string segment = stream_path.substr(segment_start,
                                                   segment_end - segment_start);
    if (segment.empty()) {
      std::cerr << "gsb run: --stream contains an empty segment path\n";
      return 2;
    }
    stream_paths.push_back(segment);
    if (comma == std::string::npos) {
      break;
    }
    segment_start = comma + 1;
  }

  std::string records_path;
  std::string summary_path;
  if (const auto out = arguments.find("out"); out != arguments.end()) {
    const std::filesystem::path path(out->second);
    if (path.extension() == ".jsonl" || path.extension() == ".gsbo") {
      records_path = path.string();
      summary_path = path.string() + ".summary.json";
    } else {
      std::error_code ec;
      std::filesystem::create_directories(path, ec);
      if (ec) {
        std::cerr << "gsb run: cannot create output directory: " << ec.message()
                  << '\n';
        return 4;
      }
      records_path = (path / "records.jsonl").string();
      summary_path = (path / "summary.json").string();
    }
  }
  if (const auto value = arguments.find("records-out"); value != arguments.end()) {
    records_path = value->second;
  }
  if (const auto value = arguments.find("summary-out"); value != arguments.end()) {
    summary_path = value->second;
  }
  if (records_path.empty() || summary_path.empty()) {
    std::cerr << "gsb run: provide --out or both --records-out and --summary-out\n";
    return 2;
  }

  gsb::RunOptions options;
  if (!parseCanvas(arguments, options.canvas_width, options.canvas_height, error)) {
    std::cerr << "gsb run: " << error << '\n';
    return 2;
  }
  options.auto_canvas = arguments.count("canvas") == 0;
  uint64_t io_chunk = options.io_chunk_bytes;
  if (const auto it = arguments.find("chunk-size"); it != arguments.end()) {
    Arguments copy = arguments;
    copy["io-chunk"] = it->second;
    if (!parseU64(copy, "io-chunk", io_chunk, error)) {
      std::cerr << "gsb run: " << error << '\n';
      return 2;
    }
  }
  if (!parseU64(arguments, "io-chunk", io_chunk, error) || io_chunk == 0 ||
      io_chunk > 256ull * 1024ull * 1024ull) {
    std::cerr << "gsb run: --io-chunk must be in 1..268435456\n";
    return 2;
  }
  options.io_chunk_bytes = static_cast<size_t>(io_chunk);

  gsb::RunResult result;
  if (!gsb::runKernel(stream_paths, reference_path, allowlist_path, options,
                      result, error)) {
    std::cerr << "gsb run: " << error << '\n';
    return 3;
  }
  if (!gsb::writeResultFiles(records_path, summary_path, result, error)) {
    std::cerr << "gsb run: " << error << '\n';
    return 4;
  }
  std::cout << "{\"records\":" << result.summary.records
            << ",\"presentable\":" << result.summary.presentable
            << ",\"needs_review\":" << result.summary.needs_review
            << ",\"return_to_station\":" << result.summary.return_to_station
            << ",\"records_file\":\"" << gsb::jsonEscape(records_path)
            << "\",\"summary_file\":\"" << gsb::jsonEscape(summary_path)
            << "\"}\n";
  return 0;
}

int generateCommand(const Arguments& arguments) {
  std::string error;
  gsb::GenerateOptions options;
  options.profile = "smoke";
  if (const auto it = arguments.find("profile"); it != arguments.end()) {
    options.profile = it->second;
  }
  if (!require(arguments, "out-dir", options.out_dir, error)) {
    std::cerr << "gsb generate: " << error << '\n';
    return 2;
  }
  uint64_t seed = options.seed;
  uint64_t records = options.records;
  uint64_t target_bytes = options.target_bytes;
  uint64_t chunk_bytes = options.chunk_bytes;
  if (!parseU64(arguments, "seed", seed, error) ||
      !parseU64(arguments, "records", records, error) ||
      !parseU64(arguments, "target-bytes", target_bytes, error) ||
      !parseU64(arguments, "chunk-bytes", chunk_bytes, error)) {
    std::cerr << "gsb generate: " << error << '\n';
    return 2;
  }
  if (records > UINT32_MAX || chunk_bytes == 0 || chunk_bytes > 8ull * 1024ull * 1024ull) {
    std::cerr << "gsb generate: invalid numeric option\n";
    return 2;
  }
  options.seed = seed;
  options.records = static_cast<uint32_t>(records);
  options.target_bytes = target_bytes;
  options.chunk_bytes = static_cast<uint32_t>(chunk_bytes);
  options.tail_truncate = arguments.count("tail-truncate") != 0;
  if (!parseCanvas(arguments, options.width, options.height, error)) {
    std::cerr << "gsb generate: " << error << '\n';
    return 2;
  }

  gsb::GenerateReport report;
  if (!gsb::generateCorpus(options, report, error)) {
    std::cerr << "gsb generate: " << error << '\n';
    return 3;
  }
  std::cout << "{\"stream\":\"" << gsb::jsonEscape(report.stream_path)
            << "\",\"reference\":\"" << gsb::jsonEscape(report.reference_path)
            << "\",\"allowlist\":\"" << gsb::jsonEscape(report.allowlist_path)
            << "\",\"manifest\":\"" << gsb::jsonEscape(report.manifest_path)
            << "\",\"records\":" << report.record_count
            << ",\"frames\":" << report.frame_count
            << ",\"stream_bytes\":" << report.stream_bytes << "}\n";
  return 0;
}

}

int main(int argc, char** argv) {
  if (argc < 2) {
    usage(std::cerr);
    return 2;
  }
  const std::string command = argv[1];
  if (command == "--help" || command == "-h" || command == "help") {
    usage(std::cout);
    return 0;
  }
  Arguments arguments;
  std::string error;
  if (!parseArguments(argc, argv, arguments, error)) {
    std::cerr << "gsb: " << error << '\n';
    usage(std::cerr);
    return 2;
  }
  if (command == "run") {
    return runCommand(arguments);
  }
  if (command == "generate") {
    return generateCommand(arguments);
  }
  std::cerr << "gsb: unknown command " << command << '\n';
  usage(std::cerr);
  return 2;
}
