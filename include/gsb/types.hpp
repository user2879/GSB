#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gsb {

constexpr uint32_t kDefaultCanvasWidth = 512;
constexpr uint32_t kDefaultCanvasHeight = 512;
constexpr uint32_t kMaxRecordBytes = 64u * 1024u * 1024u;
constexpr uint32_t kMaxFramePayload = 8u * 1024u * 1024u;

enum class FrameType : uint8_t {
  Metadata = 1,
  PathChunk = 2,
};

enum class RecordState : uint8_t {
  Complete = 0,
  Incomplete = 1,
  Truncated = 2,
  MissingMetadata = 3,
  EmptyOperation = 4,
  SinglePointSubpath = 5,
  DeclaredPointMismatch = 6,
  InvalidPath = 7,
  DuplicateConflict = 8,
};

enum class Conclusion : uint8_t {
  Presentable = 0,
  NeedsReview = 1,
  ReturnToStation = 2,
};

const char* frameTypeName(FrameType value);
const char* recordStateName(RecordState value);
const char* conclusionName(Conclusion value);

struct BBox {
  bool valid = false;
  int64_t min_x = 0;
  int64_t min_y = 0;
  int64_t max_x = -1;
  int64_t max_y = -1;

  bool operator==(const BBox& other) const {
    return valid == other.valid && min_x == other.min_x && min_y == other.min_y &&
           max_x == other.max_x && max_y == other.max_y;
  }
  bool operator!=(const BBox& other) const { return !(*this == other); }
};

struct MaskSummary {
  uint32_t width = kDefaultCanvasWidth;
  uint32_t height = kDefaultCanvasHeight;
  uint64_t valid_pixels = 0;
  BBox bbox;
  uint64_t digest = 0;
};

struct ReferenceRecord {
  bool present = false;
  uint32_t width = kDefaultCanvasWidth;
  uint32_t height = kDefaultCanvasHeight;
  uint64_t valid_pixels = 0;
  BBox bbox;
  uint64_t digest = 0;
  bool has_digest = false;
  RecordState declared_state = RecordState::Complete;
  bool has_declared_state = false;
  std::vector<std::string> flags;
  uint64_t source_line = 0;
};

struct PathDecodeStats {
  uint64_t declared_points = 0;
  uint64_t actual_points = 0;
  uint64_t operations = 0;
  uint64_t subpaths = 0;
  uint64_t single_point_subpaths = 0;
  uint64_t empty_operations = 0;
  uint64_t implicit_commands = 0;
  uint64_t closed_subpaths = 0;
  bool saw_end = false;
};

struct FrameMeta {
  uint64_t record_id = 0;
  uint32_t total_path_bytes = 0;
  uint32_t declared_points = 0;
  uint64_t stream_offset = 0;
};

struct PathChunk {
  uint32_t offset = 0;
  std::vector<uint8_t> bytes;
  uint64_t stream_offset = 0;
};

struct PendingRecord {
  uint64_t record_id = 0;
  bool has_meta = false;
  bool conflicting_meta = false;
  bool conflict = false;
  bool truncated = false;
  uint32_t total_path_bytes = 0;
  uint32_t declared_points = 0;
  uint64_t first_stream_offset = UINT64_MAX;
  uint64_t last_stream_offset = 0;
  uint64_t metadata_count = 0;
  uint64_t chunk_count = 0;
  uint64_t duplicate_chunk_count = 0;
  uint64_t covered_bytes = 0;
  uint32_t max_chunk_end = 0;
  std::vector<uint8_t> bytes;
  std::vector<uint64_t> coverage;
  std::vector<PathChunk> unordered_chunks;
};

struct InputDiagnostic {
  std::string category;
  std::string detail;
  uint64_t stream_offset = 0;
  uint64_t record_id = 0;
  bool has_record_id = false;
};

struct RunOptions {
  uint32_t canvas_width = kDefaultCanvasWidth;
  uint32_t canvas_height = kDefaultCanvasHeight;
  bool auto_canvas = true;
  size_t io_chunk_bytes = 1024u * 1024u;
  bool verify_reference_status = true;
};

struct RecordResult {
  uint64_t record_id = 0;
  RecordState state = RecordState::Incomplete;
  Conclusion conclusion = Conclusion::ReturnToStation;
  std::string reason;
  std::vector<std::string> reason_categories;
  bool complete = false;
  bool truncated = false;
  bool metrics_reliable = false;
  bool allowlisted = false;
  bool reference_present = false;
  bool reproduction_match = false;
  bool pixel_match = false;
  bool bbox_match = false;
  bool state_match = true;

  uint64_t metadata_count = 0;
  uint64_t chunk_count = 0;
  uint64_t duplicate_chunk_count = 0;
  uint64_t received_bytes = 0;
  uint64_t missing_bytes = 0;
  uint64_t declared_points = 0;
  uint64_t actual_points = 0;
  uint64_t operations = 0;
  uint64_t subpaths = 0;
  uint64_t single_point_subpaths = 0;
  uint64_t empty_operations = 0;
  uint64_t implicit_commands = 0;
  uint64_t closed_subpaths = 0;

  bool has_mask = false;
  MaskSummary mask;

  int64_t pixel_delta = 0;
  int64_t bbox_left_delta = 0;
  int64_t bbox_top_delta = 0;
  int64_t bbox_right_delta = 0;
  int64_t bbox_bottom_delta = 0;
  int64_t bbox_delta = 0;
};

struct RunSummary {
  uint64_t input_bytes = 0;
  uint64_t frame_count = 0;
  uint64_t metadata_frames = 0;
  uint64_t chunk_frames = 0;
  uint64_t records = 0;
  uint64_t complete_records = 0;
  uint64_t incomplete_records = 0;
  uint64_t presentable = 0;
  uint64_t needs_review = 0;
  uint64_t return_to_station = 0;
  uint64_t allowlisted = 0;
  uint64_t allowlist_disagreements = 0;
  uint64_t reference_records = 0;
  uint64_t reproduction_checked = 0;
  uint64_t reproduction_matched = 0;
  uint64_t pixel_matched = 0;
  uint64_t bbox_matched = 0;
  uint64_t status_checked = 0;
  uint64_t status_mismatches = 0;
  uint64_t truncated_frames = 0;
  uint64_t diagnostics = 0;
  double elapsed_ms = 0.0;
  uint64_t peak_rss_kib = 0;
};

struct RunResult {
  RunSummary summary;
  std::vector<RecordResult> records;
  std::vector<InputDiagnostic> diagnostics;
};

}
