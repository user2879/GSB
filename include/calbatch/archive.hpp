#pragma once

#include "calbatch/ledger.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace calbatch {

struct ArchiveOptions {
    std::vector<std::string> inputs;
    std::string manifest_path;
    std::string output_dir;
    std::size_t chunk_size = 1u << 20;
};

struct InputFileInfo {
    std::string path;
    std::string name;
    uint64_t bytes = 0;
    uint64_t complete_records = 0;
    uint64_t tail_bytes = 0;
};

struct BatchReport {
    LedgerKey key;
    bool in_manifest = false;
    bool observed = false;
    uint64_t complete_blocks = 0;
    uint64_t accepted_records = 0;
    uint64_t zero_sectors = 0;
    uint64_t tail_fragments = 0;
    uint64_t malformed_records = 0;
    uint64_t observed_over_limit = 0;
    uint64_t expected_records = 0;
    uint64_t expected_over_limit = 0;
    bool has_limits = false;
    double lower_limit = 0.0;
    double upper_limit = 100.0;
    uint64_t file_mask = 0;
    std::vector<std::string> source_files;
    int source_file_count = 0;
    bool cross_file = false;
    int64_t record_delta = 0;
    int64_t over_limit_delta = 0;
    bool record_match = false;
    bool over_limit_match = false;
    bool batch_set_match = false;
    std::string status;
    std::string action_code;
    std::string recommendation;
};

struct StationReport {
    uint32_t station_id = 0;
    bool in_manifest = false;
    bool observed = false;
    uint64_t expected_records = 0;
    uint64_t observed_records = 0;
    int manifest_batch_count = 0;
    int observed_batch_count = 0;
    uint64_t zero_sectors = 0;
    uint64_t tail_fragments = 0;
    bool count_match = false;
    bool batch_set_match = false;
    bool match = false;
    std::string action_code;
    std::string recommendation;
};

struct DifferenceReport {
    std::string scope;
    uint32_t station_id = 0;
    uint32_t batch_id = 0;
    std::string issue_type;
    uint64_t expected_records = 0;
    uint64_t observed_records = 0;
    int64_t record_delta = 0;
    uint64_t expected_over_limit = 0;
    uint64_t observed_over_limit = 0;
    int64_t over_limit_delta = 0;
    std::string evidence;
    std::string action_code;
    std::string recommendation;
};

struct ArchiveResult {
    std::string output_dir;
    std::vector<InputFileInfo> files;
    std::vector<StationReport> stations;
    std::vector<BatchReport> batches;
    std::vector<DifferenceReport> differences;
    std::vector<std::string> outputs;

    uint64_t total_input_bytes = 0;
    uint64_t complete_blocks = 0;
    uint64_t accepted_records = 0;
    uint64_t zero_sectors = 0;
    uint64_t tail_fragments = 0;
    uint64_t malformed_records = 0;
    uint64_t station_count = 0;
    uint64_t batch_conclusion_count = 0;
    uint64_t cross_file_batch_count = 0;
    uint64_t manifest_station_count = 0;
    uint64_t manifest_batch_count = 0;
    uint64_t matched_stations = 0;
    uint64_t matched_ledger_rows = 0;
    uint64_t anomalous_station_count = 0;
    uint64_t identity_difference = 0;
    uint64_t duplicate_batch_conclusions = 0;
    double elapsed_seconds = 0.0;
    uint64_t peak_rss_kib = 0;
    std::string selected_performance_band;
};

class ArchiveEngine {
public:
    ArchiveResult run(const ArchiveOptions& options);
};

} // namespace calbatch
