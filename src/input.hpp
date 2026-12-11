#pragma once

#include "common.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gsb {

struct RecordLoadResult {
  std::vector<BatchStats> batches;
  std::unordered_map<std::string, std::uint32_t> batch_index;
  ExclusionCounts unassigned_exclusions;
  std::uint64_t total_records = 0;
  std::uint64_t skipped_marking_records = 0;
  std::uint64_t rows_without_recapture_date = 0;

  std::uint32_t findBatch(const std::string& id) const {
    const auto it = batch_index.find(id);
    return it == batch_index.end() ? std::numeric_limits<std::uint32_t>::max()
                                   : it->second;
  }
};

struct ArchiveData {
  std::vector<ArchiveEntry> entries;
  std::string path;
};

struct ConclusionData {
  std::vector<ReferenceConclusion> entries;
  std::string path;
  std::uint64_t explicit_positive = 0;
  std::uint64_t explicit_negative = 0;
};

RecordLoadResult loadRecords(const std::string& path, char forced_delimiter = '\0');

ArchiveData loadArchive(const std::string& path, char forced_delimiter = '\0');

ConclusionData loadConclusions(const std::string& path,
                               char forced_delimiter = '\0');

bool parseDateValue(const std::string& input, std::uint32_t& out);

}  // namespace gsb
