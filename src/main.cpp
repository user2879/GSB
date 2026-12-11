#include "analyzer.hpp"
#include "input.hpp"
#include "options.hpp"
#include "report.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#if defined(__linux__)
#include <sys/resource.h>
#endif

namespace {

double peakRssMiB() {
#if defined(__linux__)
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
  }
#endif
  return 0.0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const auto start = std::chrono::steady_clock::now();
    gsb::Options options = gsb::parseOptions(argc, argv);
    if (options.help) {
      gsb::printUsage(argv[0]);
      return 0;
    }

    gsb::RecordLoadResult records =
        gsb::loadRecords(options.input_path, options.delimiter);
    gsb::ArchiveData archive =
        gsb::loadArchive(options.archive_path, options.delimiter);
    gsb::ConclusionData conclusions =
        gsb::loadConclusions(options.conclusions_path, options.delimiter);
    gsb::AnalysisResult result =
        gsb::analyze(std::move(records), archive, conclusions, options);

    const auto before_output = std::chrono::steady_clock::now();
    gsb::PerformanceInfo performance;
    performance.elapsed_seconds =
        std::chrono::duration<double>(before_output - start).count();
    performance.peak_rss_mib = peakRssMiB();
    performance.records_per_second =
        performance.elapsed_seconds > 0.0
            ? static_cast<double>(result.summary.total_records) /
                  performance.elapsed_seconds
            : 0.0;

    if (options.output_path == "-") {
      gsb::writeJsonReport(std::cout, result, options, performance,
                           options.archive_path, options.conclusions_path);
    } else {
      std::ofstream output(options.output_path);
      if (!output) {
        throw std::runtime_error("cannot write report: " + options.output_path);
      }
      gsb::writeJsonReport(output, result, options, performance,
                           options.archive_path, options.conclusions_path);
      if (!options.quiet) {
        gsb::writeTerminalSummary(std::cout, result, options, performance);
        std::cout << "JSON report: " << options.output_path << '\n';
      }
    }

    gsb::writeBatchCsv(options.batch_csv_path, result);
    gsb::writeExclusionsCsv(options.exclusions_csv_path, result);
    gsb::writeRecommendationsCsv(options.recommendations_csv_path, result, options);
    gsb::writePairwiseCsv(options.pairwise_csv_path, result);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "gsb_report: " << error.what() << '\n';
    return 1;
  }
}
