#include "specfmt/format.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace specfmt {
namespace {

void put_u32(std::uint8_t* p, std::uint32_t value) {
  p[0] = static_cast<std::uint8_t>(value);
  p[1] = static_cast<std::uint8_t>(value >> 8);
  p[2] = static_cast<std::uint8_t>(value >> 16);
  p[3] = static_cast<std::uint8_t>(value >> 24);
}

std::uint32_t get_u32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

void put_u64(std::uint8_t* p, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    p[i] = static_cast<std::uint8_t>(value >> (8 * i));
  }
}

std::uint64_t get_u64(const std::uint8_t* p) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  }
  return value;
}

bool iequals_suffix(std::string_view text, std::string_view suffix) {
  if (text.size() < suffix.size()) return false;
  std::size_t start = text.size() - suffix.size();
  for (std::size_t i = 0; i < suffix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(text[start + i])) !=
        std::tolower(static_cast<unsigned char>(suffix[i]))) {
      return false;
    }
  }
  return true;
}

void put_varint(std::uint8_t*& p, std::uint32_t value) {
  while (value >= 0x80) {
    *p++ = static_cast<std::uint8_t>((value & 0x7f) | 0x80);
    value >>= 7;
  }
  *p++ = static_cast<std::uint8_t>(value);
}

bool get_varint(const std::uint8_t*& p, const std::uint8_t* end,
                std::uint32_t& value) {
  value = 0;
  int shift = 0;
  while (p < end && shift <= 28) {
    const std::uint8_t byte = *p++;
    value |= static_cast<std::uint32_t>(byte & 0x7f) << shift;
    if ((byte & 0x80) == 0) return true;
    shift += 7;
  }
  return false;
}

}  // namespace

const char* field_id_name(std::uint8_t id) {
  switch (id) {
    case 1:
      return "species";
    case 2:
      return "locality";
    case 3:
      return "notes";
    case 4:
      return "collector";
    default:
      return "unknown";
  }
}

const char* field_name_zh(std::uint8_t id) {
  switch (id) {
    case 1:
      return "物种名";
    case 2:
      return "产地";
    case 3:
      return "备注";
    case 4:
      return "采集人";
    default:
      return "未知字段";
  }
}

const char* verdict_name(Verdict value) {
  switch (value) {
    case Verdict::invalid:
      return "invalid";
    case Verdict::valid:
      return "valid";
    case Verdict::unfinished:
      return "unfinished";
  }
  return "unknown";
}

const char* boundary_name(Boundary value) {
  switch (value) {
    case Boundary::normal:
      return "normal";
    case Boundary::empty:
      return "empty";
    case Boundary::single_byte:
      return "single_byte";
    case Boundary::bom_prefixed:
      return "bom_prefixed";
    case Boundary::partial:
      return "partial";
    case Boundary::missing:
      return "missing";
  }
  return "unknown";
}

const char* record_status_name(RecordStatus value) {
  switch (value) {
    case RecordStatus::complete:
      return "complete";
    case RecordStatus::unfinished_tail:
      return "unfinished_tail";
  }
  return "unknown";
}

void encode_record_row(const RecordResult& record,
                       std::uint8_t out[kRecordRowSize]) {
  std::memset(out, 0, kRecordRowSize);
  put_u32(out + 0, record.global_index);
  put_u32(out + 4, record.batch_id);
  put_u32(out + 8, record.record_in_batch);
  out[12] = static_cast<std::uint8_t>(record.status);
  out[13] = record.missing_mask;
  out[14] = record.complete_fields;
  out[15] = record.reserved;
  for (int i = 0; i < kFieldCount; ++i) {
    std::uint8_t* p = out + 16 + i * 12;
    p[0] = static_cast<std::uint8_t>(record.fields[i].verdict);
    p[1] = static_cast<std::uint8_t>(record.fields[i].boundary);
    p[2] = record.fields[i].category;
    p[3] = record.fields[i].flags;
    put_u32(p + 4, record.fields[i].length);
    put_u32(p + 8, record.fields[i].offset);
  }
}

bool decode_record_row(const std::uint8_t in[kRecordRowSize],
                       RecordResult& record) {
  record.global_index = get_u32(in + 0);
  record.batch_id = get_u32(in + 4);
  record.record_in_batch = get_u32(in + 8);
  record.status = static_cast<RecordStatus>(in[12]);
  record.missing_mask = in[13];
  record.complete_fields = in[14];
  record.reserved = in[15];
  for (int i = 0; i < kFieldCount; ++i) {
    const std::uint8_t* p = in + 16 + i * 12;
    record.fields[i].verdict = static_cast<Verdict>(p[0]);
    record.fields[i].boundary = static_cast<Boundary>(p[1]);
    record.fields[i].category = p[2];
    record.fields[i].flags = p[3];
    record.fields[i].length = get_u32(p + 4);
    record.fields[i].offset = get_u32(p + 8);
  }
  return record.status == RecordStatus::complete ||
         record.status == RecordStatus::unfinished_tail;
}

void encode_result_header(std::uint8_t out[kResultHeaderSize],
                          std::uint64_t record_count,
                          std::uint32_t batch_count) {
  std::memset(out, 0, kResultHeaderSize);
  std::memcpy(out, kResultMagic.data(), kResultMagic.size());
  put_u32(out + 8, kResultVersion);
  put_u32(out + 12, 0);
  put_u64(out + 16, record_count);
  put_u32(out + 24, batch_count);
}

bool decode_result_header(const std::uint8_t in[kResultHeaderSize],
                          std::uint32_t& version,
                          std::uint32_t& row_size,
                          std::uint64_t& record_count,
                          std::uint32_t& batch_count) {
  if (std::memcmp(in, kResultMagic.data(), kResultMagic.size()) != 0) {
    return false;
  }
  version = get_u32(in + 8);
  row_size = get_u32(in + 12);
  record_count = get_u64(in + 16);
  batch_count = get_u32(in + 24);
  return version == kResultVersion && row_size == 0;
}

std::size_t encode_compact_record(const RecordResult& record,
                                  std::uint8_t out[kCompactRecordMaxBytes]) {
  std::uint8_t* p = out;
  *p++ = static_cast<std::uint8_t>(static_cast<std::uint8_t>(record.status) |
                                   ((record.complete_fields & 0x07u) << 1) |
                                   ((record.missing_mask & 0x0fu) << 4));
  for (int i = 0; i < kFieldCount; ++i) {
    const FieldResult& field = record.fields[i];
    *p++ = static_cast<std::uint8_t>((static_cast<std::uint8_t>(field.verdict) & 0x03u) |
                                     ((static_cast<std::uint8_t>(field.boundary) & 0x07u) << 2) |
                                     ((field.category & 0x07u) << 5));
    put_varint(p, field.length);
    if (field.verdict == Verdict::invalid) {
      put_varint(p, field.offset);
    }
  }
  return static_cast<std::size_t>(p - out);
}

bool decode_compact_record(const std::uint8_t* data, std::size_t size,
                           std::size_t& consumed, RecordResult& record) {
  if (size == 0) return false;
  const std::uint8_t* p = data;
  const std::uint8_t* end = data + size;
  const std::uint8_t control = *p++;
  record.status = static_cast<RecordStatus>(control & 0x01u);
  record.complete_fields = static_cast<std::uint8_t>((control >> 1) & 0x07u);
  record.missing_mask = static_cast<std::uint8_t>((control >> 4) & 0x0fu);
  record.batch_id = 0;
  record.record_in_batch = 0;
  record.global_index = 0;
  record.reserved = 0;
  for (int i = 0; i < kFieldCount; ++i) {
    if (p >= end) return false;
    const std::uint8_t meta = *p++;
    FieldResult& field = record.fields[i];
    field.verdict = static_cast<Verdict>(meta & 0x03u);
    field.boundary = static_cast<Boundary>((meta >> 2) & 0x07u);
    field.category = static_cast<std::uint8_t>((meta >> 5) & 0x07u);
    field.flags = 0;
    if (!get_varint(p, end, field.length)) return false;
    field.offset = 0;
    if (field.verdict == Verdict::invalid &&
        !get_varint(p, end, field.offset)) {
      return false;
    }
  }
  consumed = static_cast<std::size_t>(p - data);
  return true;
}

bool parse_byte_size(std::string_view text, std::uint64_t& value) {
  if (text.empty()) return false;
  std::uint64_t multiplier = 1;
  std::string_view number = text;
  if (iequals_suffix(text, "gib")) {
    multiplier = 1024ull * 1024 * 1024;
    number = text.substr(0, text.size() - 3);
  } else if (iequals_suffix(text, "mib")) {
    multiplier = 1024ull * 1024;
    number = text.substr(0, text.size() - 3);
  } else if (iequals_suffix(text, "kib")) {
    multiplier = 1024ull;
    number = text.substr(0, text.size() - 3);
  } else if (iequals_suffix(text, "gb")) {
    multiplier = 1000ull * 1000 * 1000;
    number = text.substr(0, text.size() - 2);
  } else if (iequals_suffix(text, "mb")) {
    multiplier = 1000ull * 1000;
    number = text.substr(0, text.size() - 2);
  } else if (iequals_suffix(text, "kb")) {
    multiplier = 1000ull;
    number = text.substr(0, text.size() - 2);
  } else if (iequals_suffix(text, "b")) {
    number = text.substr(0, text.size() - 1);
  }
  if (number.empty()) return false;
  std::uint64_t parsed = 0;
  for (char c : number) {
    if (c < '0' || c > '9') return false;
    const std::uint64_t digit = static_cast<unsigned>(c - '0');
    if (parsed > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) {
      return false;
    }
    parsed = parsed * 10 + digit;
  }
  if (multiplier != 0 &&
      parsed > std::numeric_limits<std::uint64_t>::max() / multiplier) {
    return false;
  }
  value = parsed * multiplier;
  return true;
}

std::string json_escape(std::string_view input) {
  std::string result;
  result.reserve(input.size() + 8);
  static constexpr char kHex[] = "0123456789abcdef";
  for (unsigned char c : input) {
    switch (c) {
      case '"':
        result += "\\\"";
        break;
      case '\\':
        result += "\\\\";
        break;
      case '\b':
        result += "\\b";
        break;
      case '\f':
        result += "\\f";
        break;
      case '\n':
        result += "\\n";
        break;
      case '\r':
        result += "\\r";
        break;
      case '\t':
        result += "\\t";
        break;
      default:
        if (c < 0x20) {
          result += "\\u00";
          result += kHex[c >> 4];
          result += kHex[c & 0x0f];
        } else {
          result += static_cast<char>(c);
        }
    }
  }
  return result;
}

}  // namespace specfmt
