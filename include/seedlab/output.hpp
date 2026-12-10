#pragma once

#include "seedlab/types.hpp"

#include <filesystem>

namespace seedlab {

struct OutputPaths {
  std::filesystem::path directory;
  std::filesystem::path estimates;
  std::filesystem::path daily_series;
  std::filesystem::path resample_list;
  std::filesystem::path ranking;
  std::filesystem::path events;
  std::filesystem::path summary;
};

OutputPaths write_outputs(const std::filesystem::path& output_dir,
                         const std::vector<BatchResult>& results,
                         const RunSummary& summary);

}  // namespace seedlab
