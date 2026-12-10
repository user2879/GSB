#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "diffraction/io.hpp"
#include "diffraction/json.hpp"
#include "diffraction/model.hpp"
#include "diffraction/scorer.hpp"

namespace {

void usage(const char* argv0) {
  std::cout << "Usage: " << argv0 << " INPUT OUTPUT [--top-k N]\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::string input_path;
  std::string output_path;
  std::size_t top_k = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "-h" || argument == "--help") {
      usage(argv[0]);
      return 0;
    }
    if ((argument == "--top-k" || argument == "-k") && i + 1 < argc) {
      top_k = static_cast<std::size_t>(std::stoul(argv[++i]));
      continue;
    }
    if (argument.rfind("--top-k=", 0) == 0) {
      top_k = static_cast<std::size_t>(std::stoul(argument.substr(8)));
      continue;
    }
    if (input_path.empty()) input_path = argument;
    else if (output_path.empty()) output_path = argument;
    else {
      std::cerr << "unexpected argument: " << argument << '\n';
      return 2;
    }
  }
  if (input_path.empty() || output_path.empty()) {
    usage(argv[0]);
    return 2;
  }

  std::string io_error;
  if (!diffraction::resolveInputPath(input_path, io_error)) {
    std::cerr << io_error << '\n';
    return 1;
  }
  std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
  if (!output) {
    std::cerr << "cannot write reference file: " << output_path << '\n';
    return 1;
  }

  bool ok = diffraction::forEachJsonRecord(
      input_path,
      [&](diffraction::Json&& record, std::size_t ordinal, const std::string& parse_error) {
        if (!parse_error.empty()) return;
        diffraction::ParsedIndex index;
        std::string parse_error_record;
        if (!diffraction::parseIndexRecord(record, ordinal, index, parse_error_record)) return;
        diffraction::BatchIndexResult result =
            diffraction::processIndex(index, top_k, diffraction::ScoreMode::HighPrecision);
        if (result.decision == "undeterminable" || result.candidates.empty()) return;
        output << "{\"index_id\":\"" << diffraction::escapeJsonString(result.index_id)
               << "\",\"candidates\":[";
        for (std::size_t i = 0; i < result.candidates.size(); ++i) {
          if (i != 0) output << ',';
          output << "{\"reflection_id\":\""
                 << diffraction::escapeJsonString(result.candidates[i].reflection_id)
                 << "\",\"score\":" << diffraction::formatDouble(result.candidates[i].score)
                 << '}';
        }
        output << "]}\n";
      },
      io_error);
  if (!ok) {
    std::cerr << io_error << '\n';
    return 1;
  }
  if (!output) {
    std::cerr << "failed while writing reference file\n";
    return 1;
  }
  return 0;
}
