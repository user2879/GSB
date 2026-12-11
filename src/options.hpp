#pragma once

#include <cstdint>
#include <string>

namespace gsb {

struct Options {
  std::string input_path;
  std::string archive_path;
  std::string conclusions_path;
  std::string output_path = "report.json";
  std::string batch_csv_path;
  std::string exclusions_csv_path;
  std::string recommendations_csv_path;
  std::string pairwise_csv_path;
  char delimiter = '\0';
  double coverage_target = 24.0;
  double coverage_sufficiency = 0.40;
  double low_coverage_cutoff = 0.10;
  double archive_band = 0.019;
  double fdr = 0.02;
  double min_rate_ratio = 1.20;
  std::uint64_t min_test_support = 1;
  double workday_hours = 8.0;
  bool emit_all_pairs = false;
  bool quiet = false;
  bool help = false;
};

Options parseOptions(int argc, char** argv);

void printUsage(const char* program);

}  // namespace gsb
