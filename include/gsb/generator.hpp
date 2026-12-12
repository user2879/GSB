#pragma once

#include "gsb/types.hpp"

#include <cstdint>
#include <string>

namespace gsb {

struct GenerateOptions {
  std::string profile = "smoke";
  std::string out_dir;
  uint32_t width = kDefaultCanvasWidth;
  uint32_t height = kDefaultCanvasHeight;
  uint64_t seed = 20261212;
  uint32_t records = 0;
  uint64_t target_bytes = 0;
  bool tail_truncate = false;
  uint32_t chunk_bytes = 8192;
};

struct GenerateReport {
  std::string stream_path;
  std::string reference_path;
  std::string allowlist_path;
  std::string manifest_path;
  uint64_t stream_bytes = 0;
  uint64_t frame_count = 0;
  uint64_t record_count = 0;
  uint64_t presentable_count = 0;
  uint64_t needs_review_count = 0;
  uint64_t return_count = 0;
  uint64_t truncated_frames = 0;
};

bool generateCorpus(const GenerateOptions& options, GenerateReport& report,
                    std::string& error);

}
