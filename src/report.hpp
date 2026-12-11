#pragma once

#include "analyzer.hpp"
#include "common.hpp"
#include "options.hpp"

#include <iosfwd>
#include <string>

namespace gsb {

struct PerformanceInfo {
  double elapsed_seconds = 0.0;
  double peak_rss_mib = 0.0;
  double records_per_second = 0.0;
};

void writeJsonReport(std::ostream& out, const AnalysisResult& result,
                     const Options& options, const PerformanceInfo& performance,
                     const std::string& archive_path,
                     const std::string& conclusions_path);

void writeBatchCsv(const std::string& path, const AnalysisResult& result);

void writeExclusionsCsv(const std::string& path, const AnalysisResult& result);

void writeRecommendationsCsv(const std::string& path,
                             const AnalysisResult& result,
                             const Options& options);

void writePairwiseCsv(const std::string& path, const AnalysisResult& result);

void writeTerminalSummary(std::ostream& out, const AnalysisResult& result,
                          const Options& options,
                          const PerformanceInfo& performance);

}  // namespace gsb
