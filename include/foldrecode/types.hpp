#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace foldrecode {

// Business error / status codes used by the archive kernel.
inline constexpr const char* kCodeUnmapped = "E_CODE_UNMAPPED";
inline constexpr const char* kColumnMismatch = "E_COLUMN_MISMATCH";
inline constexpr const char* kMapEntryMissing = "E_MAP_ENTRY_MISSING";

enum class Width : uint8_t { W1 = 1, W2 = 2, W4 = 4 };

inline bool valid_width(uint32_t w) { return w == 1 || w == 2 || w == 4; }

inline uint64_t width_max(uint32_t w) {
  switch (w) {
    case 1: return 0xFFu;
    case 2: return 0xFFFFu;
    case 4: return 0xFFFFFFFFull;
    default: return 0;
  }
}

enum class ColumnStatus : uint8_t {
  Consistent = 0,      // every position matches the independent reference
  ContainsUnmapped = 1,
  EmptyMap = 2,
  ColumnMismatch = 3,
  MapEntryMissing = 4,
  NotEvaluated = 5,
};

const char* status_name(ColumnStatus s);

enum class MapKind : uint8_t {
  Empty = 0,
  Identity = 1,
  Permutation = 2,
  ManyToOne = 3,
  Partial = 4,
};

const char* map_kind_name(MapKind k);

struct MapEntry {
  uint32_t old_code = 0;
  uint32_t new_code = 0;
};

struct ColumnSpec {
  std::string id;            // stable, human-readable column id
  uint32_t column_index = 0; // zero-based position in the batch
  uint64_t length = 0;
  uint32_t width = 0;        // 1, 2 or 4 bytes
  uint32_t out_width = 0;    // 0 means same as width
  std::vector<uint32_t> dictionary;
  std::vector<MapEntry> mapping;

  // Parser / loader diagnostics.  They are filled before a recoder is built.
  bool header_mismatch = false;
  std::string header_error_code;
  std::string header_message;

  // Optional absolute or manifest-relative payload locations.  The batch
  // loader owns the actual mapping / file descriptors.
  std::string payload_path;
  uint64_t payload_offset = 0;
  uint64_t payload_bytes = 0;

  std::string reference_path;
  uint64_t reference_offset = 0;
  uint64_t reference_bytes = 0;

  uint32_t effective_out_width() const { return out_width ? out_width : width; }
  uint64_t expected_payload_bytes() const { return length * width; }
  uint64_t output_bytes() const { return length * effective_out_width(); }
};

struct PositionIssue {
  uint64_t position = 0;
  uint32_t original_code = 0;
};

// A capped diagnostic record.  The full counters in ColumnReport always count
// every event; only the vectors are truncated by the batch-wide 4096-record
// budget.
struct DiagnosticRecord {
  std::string kind;       // position | missing_code | difference | column
  std::string code;       // E_CODE_UNMAPPED / E_MAP_ENTRY_MISSING / ...
  std::string column_id;
  uint32_t column_index = 0;
  uint64_t position = 0;
  uint32_t original_code = 0;
  uint32_t expected_code = 0;
  uint32_t output_code = 0;
  std::string message;
};

struct ColumnReport {
  std::string id;
  uint32_t column_index = 0;
  uint64_t length = 0;
  uint32_t width = 0;
  uint32_t out_width = 0;
  ColumnStatus status = ColumnStatus::NotEvaluated;
  MapKind map_kind = MapKind::Empty;
  std::string error_code;
  std::string message;
  std::string output_path;

  uint64_t mapped_positions = 0;
  uint64_t unmapped_positions = 0;      // full count
  uint64_t missing_code_total = 0;      // full count of distinct unmapped old codes
  uint64_t difference_positions = 0;    // full count against independent reference
  bool reference_present = false;
  bool self_check_present = false;
  uint64_t self_check_differences = 0;

  std::vector<PositionIssue> unmapped_sample;
  std::vector<uint32_t> missing_codes_sample;
  std::vector<uint64_t> difference_sample;
  uint64_t unmapped_omitted = 0;
  uint64_t missing_codes_omitted = 0;
  uint64_t difference_omitted = 0;

  // Timing summary for this column (all samples are one full-column apply).
  uint64_t calls = 0;
  uint64_t time_median_ns = 0;
  uint64_t time_p95_ns = 0;
  uint64_t time_p99_ns = 0;
  uint64_t time_max_ns = 0;
  uint64_t rss_peak_bytes = 0;
  uint64_t rss_steady_baseline_bytes = 0;
  uint64_t rss_incremental_peak_bytes = 0;
  std::vector<uint64_t> call_samples_ns;
};

}  // namespace foldrecode
