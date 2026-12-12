#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "railrect/types.hpp"

namespace railrect {

void write_command_ledger(const std::string& path,
                         const std::vector<CommandRecord>& commands);
void write_dispatch_jsonl(const std::string& path,
                          const std::vector<CommandRecord>& commands);
void write_findings_jsonl(const std::string& path,
                          const std::vector<CommandRecord>& commands);
void write_latencies_jsonl(const std::string& path,
                           const std::vector<LatencySample>& latencies);
void write_summary_json(const std::string& path,
                        const std::string& mode,
                        const std::vector<CommandRecord>& commands,
                        const Metrics& metrics);
void write_dispatch_text(const std::string& path,
                         const std::vector<CommandRecord>& commands);
void write_manual_review_text(const std::string& path,
                              const std::vector<CommandRecord>& commands);

std::int64_t read_peak_rss_kib();
std::int64_t percentile_nearest_rank(std::vector<std::int64_t> values, double quantile);

}  // namespace railrect
