#pragma once

#include "gsb/types.hpp"

#include <string>
#include <vector>

namespace gsb {

bool runKernel(const std::string& stream_path, const std::string& reference_path,
               const std::string& allowlist_path, const RunOptions& options,
               RunResult& result, std::string& error);

bool runKernel(const std::vector<std::string>& stream_paths,
               const std::string& reference_path,
               const std::string& allowlist_path, const RunOptions& options,
               RunResult& result, std::string& error);

bool writeResultFiles(const std::string& records_path,
                      const std::string& summary_path,
                      const RunResult& result, std::string& error);

uint64_t currentPeakRssKiB();

}
