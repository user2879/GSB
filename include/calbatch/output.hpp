#pragma once

#include "calbatch/archive.hpp"

#include <cstdint>
#include <fstream>
#include <string>

namespace calbatch {

struct ClassificationEntry {
    std::string kind;
    std::string admissible;
    uint32_t file_index = 0;
    std::string file_name;
    uint64_t start_offset = 0;
    uint64_t end_offset = 0;
    uint64_t record_start = 0;
    uint64_t record_end = 0;
    uint64_t content_start = 0;
    uint64_t content_end = 0;
    bool has_station = false;
    bool has_batch = false;
    uint32_t station_id = 0;
    uint32_t batch_id = 0;
    std::string detail;
};

class ClassificationSink {
public:
    ClassificationSink(const std::string& output_dir);
    void write(const ClassificationEntry& entry);
    void close();

private:
    std::ofstream tsv_;
    std::ofstream jsonl_;
    uint64_t sequence_ = 0;
};

std::string jsonEscape(const std::string& value);
std::string tsvEscape(const std::string& value);
void writeStationSummary(const std::string& path, const ArchiveResult& result);
void writeBatchSummary(const std::string& path, const ArchiveResult& result);
void writeDifferences(const std::string& path, const ArchiveResult& result);
void writeArchiveReport(const std::string& path, const ArchiveResult& result);
void writeSummaryJson(const std::string& path, const ArchiveResult& result);

} // namespace calbatch
