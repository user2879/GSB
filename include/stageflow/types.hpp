#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace stageflow {

constexpr uint32_t kMaxPacketBytes = 256u * 1024u;
constexpr uint16_t kMaxSegments = 24;
constexpr uint16_t kHeaderBytes = 48;
constexpr uint64_t kNoOffset = std::numeric_limits<uint64_t>::max();

enum class StageStatus : uint8_t {
  Complete = 0,
  MissingSegments = 1,
  Unclosed = 2,
  InvalidEscape = 3,
  Malformed = 4,
};

const char* stageStatusName(StageStatus value);

struct ByteSpan {
  bool valid = false;
  uint64_t logical_start = 0;
  uint64_t logical_end = 0;
  uint64_t wire_start = 0;
  uint64_t wire_end = 0;
};

struct SegmentRef {
  uint16_t seq = 0;
  uint64_t logical_start = 0;
  uint64_t arena_offset = 0;
  uint32_t length = 0;
  uint64_t wire_payload_offset = 0;
  uint64_t packet_offset = 0;
  uint64_t capture_time_ns = 0;
};

struct MarkerSpan {
  bool present = false;
  uint64_t time_ns = 0;
  ByteSpan token;
  ByteSpan line;
};

struct FieldSpan {
  ByteSpan raw;
  ByteSpan name;
  ByteSpan value;
  ByteSpan unit;
  bool has_name = false;
  bool has_value = false;
  bool has_unit = false;
};

struct StageRecord {
  uint64_t stage_id = 0;
  std::string stage_name;
  StageStatus status = StageStatus::Malformed;

  bool has_all_segments = false;
  bool has_end_marker = false;
  bool has_illegal_escape = false;
  bool has_malformed_content = false;
  bool has_conflicting_duplicate = false;

  uint16_t segment_count = 0;
  uint16_t received_segments = 0;
  uint64_t duplicate_segments = 0;
  uint64_t invalid_escape_count = 0;
  uint64_t missing_begin_marker = 0;

  uint64_t first_wire_offset = kNoOffset;
  uint64_t last_wire_offset = 0;
  uint64_t deliverable_at_ns = 0;
  uint64_t deliverable_at_wire_offset = 0;
  uint64_t time_start_ns = 0;
  uint64_t time_end_ns = 0;

  MarkerSpan start_marker;
  MarkerSpan end_marker;
  std::vector<uint16_t> missing_segments;
  std::vector<SegmentRef> segments;
  std::vector<FieldSpan> fields;
};

struct Finding {
  std::string kind;
  uint64_t stage_id = 0;
  uint16_t segment_seq = 0;
  uint64_t offset = 0;
  uint64_t logical_offset = 0;
  std::string detail;
};

struct FieldValue {
  std::string name;
  std::string value;
  std::string unit;
  std::string raw;
  ByteSpan raw_span;
  ByteSpan name_span;
  ByteSpan value_span;
  ByteSpan unit_span;
};

struct StageQuery {
  bool found = false;
  bool complete = false;
  uint64_t stage_id = 0;
  std::string stage_name;
  StageStatus status = StageStatus::Malformed;
  uint16_t segment_count = 0;
  uint16_t received_segments = 0;
  bool has_all_segments = false;
  bool has_end_marker = false;
  bool has_illegal_escape = false;
  uint64_t duplicate_segments = 0;
  uint64_t time_start_ns = 0;
  uint64_t time_end_ns = 0;
  MarkerSpan start_marker;
  MarkerSpan end_marker;
  std::vector<uint16_t> missing_segments;
  std::vector<FieldValue> fields;
};

}  // namespace stageflow

