#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

#include "stageflow/rectifier.hpp"

namespace stageflow {

struct RunSummary {
  uint64_t input_bytes = 0;
  double elapsed_seconds = 0.0;
  size_t peak_rss_kib = 0;
  std::string arrival_mode;
};

std::string jsonEscape(std::string_view value);
std::string peakRssKiB();

void writeRecords(const std::string& path, const Rectifier& rectifier);
void writeTimeline(const std::string& path, const Rectifier& rectifier);
void writeFindings(const std::string& path, const Rectifier& rectifier);
void writeSummary(const std::string& path, const Rectifier& rectifier,
                  const RunSummary& summary);
void writeQuery(std::ostream& out, const StageQuery& query);

}  // namespace stageflow

