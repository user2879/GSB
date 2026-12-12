#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gsb {

struct PipelineOptions {
    std::string spool_directory;
    std::string output_directory;
    std::string direct_batch;
    std::vector<std::string> direct_notices;
    std::uint32_t channel_count = 0;  // 0 means infer from the batch/header
    bool keep_working = false;
    bool quiet = false;
};

struct PipelineResult {
    bool ok = false;
    bool already_finalized = false;
    std::string error;
    std::uint64_t instructions = 0;
    std::uint64_t notices = 0;
    std::uint64_t ineffective_notices = 0;
    std::uint64_t applied_notices = 0;
    double elapsed_ms = 0.0;
};

int stage_chunk(const std::string& spool_directory, const std::string& chunk_path,
                std::uint64_t offset, bool use_offset, std::string& error);
int stage_notices(const std::string& spool_directory, const std::string& notices_path,
                  std::string& error);
PipelineResult finalize(const PipelineOptions& options);

int query_tag(const std::string& output_directory, std::uint64_t tag, std::string& json,
              std::string& error);

}  // namespace gsb

