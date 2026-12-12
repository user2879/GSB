#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace specfmt {

constexpr std::string_view kToolVersion = "1.0.0";
constexpr std::string_view kWireFormat = "SpecimenField/1";
constexpr std::string_view kResultMagic = "SPFMT01";
constexpr std::uint32_t kResultVersion = 2;
constexpr std::uint32_t kResultHeaderSize = 32;
constexpr std::uint32_t kRecordRowSize = 64;
constexpr std::uint32_t kCompactRecordMaxBytes = 64;
constexpr std::uint32_t kRecordIndexInterval = 4096;
constexpr std::uint32_t kRecordIndexHeaderSize = 32;
constexpr std::uint32_t kRecordIndexEntrySize = 12;

enum class FieldId : std::uint8_t {
  species = 1,
  locality = 2,
  notes = 3,
  collector = 4,
};

constexpr int kFieldCount = 4;

inline int field_index(FieldId id) { return static_cast<int>(id) - 1; }
const char* field_id_name(std::uint8_t id);
const char* field_name_zh(std::uint8_t id);

enum class Verdict : std::uint8_t {
  invalid = 0,
  valid = 1,
  unfinished = 2,
};

enum class Boundary : std::uint8_t {
  normal = 0,
  empty = 1,
  single_byte = 2,
  bom_prefixed = 3,
  partial = 4,
  missing = 5,
};

enum class RecordStatus : std::uint8_t {
  complete = 0,
  unfinished_tail = 1,
};

const char* verdict_name(Verdict value);
const char* boundary_name(Boundary value);
const char* record_status_name(RecordStatus value);

struct FieldResult {
  Verdict verdict = Verdict::unfinished;
  Boundary boundary = Boundary::missing;
  std::uint8_t category = 0;
  std::uint8_t flags = 0;
  std::uint32_t length = 0;
  std::uint32_t offset = 0;
};

struct RecordResult {
  std::uint32_t global_index = 0;
  std::uint32_t batch_id = 0;
  std::uint32_t record_in_batch = 0;
  RecordStatus status = RecordStatus::complete;
  std::uint8_t missing_mask = 0;
  std::uint8_t complete_fields = 0;
  std::uint8_t reserved = 0;
  FieldResult fields[kFieldCount];
};

void encode_record_row(const RecordResult& record, std::uint8_t out[kRecordRowSize]);
bool decode_record_row(const std::uint8_t in[kRecordRowSize], RecordResult& record);

// Compact row encoding used by records.bin. Batch/global numbers are implicit
// in stream order and the batch table; all verdict/boundary/category/offset
// details remain explicit. Returns the number of bytes written to out.
std::size_t encode_compact_record(const RecordResult& record,
                                  std::uint8_t out[kCompactRecordMaxBytes]);
bool decode_compact_record(const std::uint8_t* data, std::size_t size,
                           std::size_t& consumed, RecordResult& record);

void encode_result_header(std::uint8_t out[kResultHeaderSize],
                          std::uint64_t record_count,
                          std::uint32_t batch_count);
bool decode_result_header(const std::uint8_t in[kResultHeaderSize],
                          std::uint32_t& version,
                          std::uint32_t& row_size,
                          std::uint64_t& record_count,
                          std::uint32_t& batch_count);

// Parse values such as 4096, 4KiB, 8MiB, 1GiB. Returns false on malformed input.
bool parse_byte_size(std::string_view text, std::uint64_t& value);

std::string json_escape(std::string_view input);

}  // namespace specfmt
