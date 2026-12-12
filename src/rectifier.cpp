#include "stageflow/rectifier.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <optional>
#include <string_view>
#include <utility>

namespace stageflow {
namespace {

constexpr uint64_t kNoLogical = std::numeric_limits<uint64_t>::max();

struct Attr {
  std::string_view key;
  size_t value_begin = 0;
  size_t value_end = 0;
  bool quoted = false;
};

struct DecodeResult {
  std::string text;
  bool valid = true;
  std::vector<uint64_t> bad_logical_offsets;
};

bool isNameChar(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}

bool isSpace(char c) { return c == ' ' || c == '\t'; }

std::vector<Attr> scanAttrs(std::string_view line, size_t begin,
                            std::vector<size_t>* malformed_offsets) {
  std::vector<Attr> attrs;
  size_t pos = begin;
  while (pos < line.size()) {
    while (pos < line.size() && isSpace(line[pos])) {
      ++pos;
    }
    if (pos == line.size()) {
      break;
    }
    const size_t key_begin = pos;
    while (pos < line.size() && isNameChar(line[pos])) {
      ++pos;
    }
    if (pos == key_begin) {
      malformed_offsets->push_back(pos);
      break;
    }
    const std::string_view key = line.substr(key_begin, pos - key_begin);
    while (pos < line.size() && isSpace(line[pos])) {
      ++pos;
    }
    if (pos == line.size() || line[pos] != '=') {
      malformed_offsets->push_back(pos == line.size() ? pos - 1 : pos);
      break;
    }
    ++pos;
    while (pos < line.size() && isSpace(line[pos])) {
      ++pos;
    }
    Attr attr;
    attr.key = key;
    if (pos < line.size() && line[pos] == '"') {
      attr.quoted = true;
      ++pos;
      attr.value_begin = pos;
      bool closed = false;
      while (pos < line.size()) {
        if (line[pos] == '\\') {
          if (pos + 1 < line.size()) {
            pos += 2;
            continue;
          }
          ++pos;
          continue;
        }
        if (line[pos] == '"') {
          attr.value_end = pos;
          ++pos;
          closed = true;
          break;
        }
        ++pos;
      }
      if (!closed) {
        attr.value_end = line.size();
        malformed_offsets->push_back(attr.value_begin - 1);
      }
    } else {
      attr.value_begin = pos;
      while (pos < line.size() && !isSpace(line[pos])) {
        ++pos;
      }
      attr.value_end = pos;
      if (attr.value_end == attr.value_begin) {
        malformed_offsets->push_back(pos == line.size() ? pos - 1 : pos);
      }
    }
    attrs.push_back(attr);
  }
  return attrs;
}

int hexValue(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

bool readHex(std::string_view text, size_t begin, size_t count,
             uint32_t* value) {
  if (begin + count > text.size()) {
    return false;
  }
  uint32_t result = 0;
  for (size_t i = 0; i < count; ++i) {
    const int digit = hexValue(text[begin + i]);
    if (digit < 0) {
      return false;
    }
    result = (result << 4u) | static_cast<uint32_t>(digit);
  }
  *value = result;
  return true;
}

void appendUtf8(uint32_t cp, std::string* out) {
  if (cp <= 0x7Fu) {
    out->push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out->push_back(static_cast<char>(0xC0u | (cp >> 6u)));
    out->push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out->push_back(static_cast<char>(0xE0u | (cp >> 12u)));
    out->push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else {
    out->push_back(static_cast<char>(0xF0u | (cp >> 18u)));
    out->push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

DecodeResult decodeEscaped(std::string_view raw, uint64_t logical_base) {
  DecodeResult result;
  result.text.reserve(raw.size());
  size_t i = 0;
  while (i < raw.size()) {
    const char c = raw[i];
    if (c != '\\') {
      result.text.push_back(c);
      ++i;
      continue;
    }
    if (i + 1 >= raw.size()) {
      result.valid = false;
      result.bad_logical_offsets.push_back(logical_base + i);
      result.text.push_back('\\');
      ++i;
      continue;
    }
    const char escaped = raw[i + 1];
    switch (escaped) {
      case '\\':
        result.text.push_back('\\');
        i += 2;
        continue;
      case '"':
        result.text.push_back('"');
        i += 2;
        continue;
      case '/':
        result.text.push_back('/');
        i += 2;
        continue;
      case 'b':
        result.text.push_back('\b');
        i += 2;
        continue;
      case 'f':
        result.text.push_back('\f');
        i += 2;
        continue;
      case 'n':
        result.text.push_back('\n');
        i += 2;
        continue;
      case 'r':
        result.text.push_back('\r');
        i += 2;
        continue;
      case 't':
        result.text.push_back('\t');
        i += 2;
        continue;
      case 'u': {
        uint32_t cp = 0;
        if (!readHex(raw, i + 2, 4, &cp)) {
          result.valid = false;
          result.bad_logical_offsets.push_back(logical_base + i);
          result.text.append(raw.substr(i, std::min<size_t>(6, raw.size() - i)));
          i += std::min<size_t>(2, raw.size() - i);
          continue;
        }
        size_t consumed = 6;
        if (cp >= 0xD800u && cp <= 0xDBFFu) {
          uint32_t low = 0;
          if (i + 12 <= raw.size() && raw[i + 6] == '\\' &&
              raw[i + 7] == 'u' && readHex(raw, i + 8, 4, &low) &&
              low >= 0xDC00u && low <= 0xDFFFu) {
            cp = 0x10000u + ((cp - 0xD800u) << 10u) + (low - 0xDC00u);
            consumed = 12;
          } else {
            result.valid = false;
            result.bad_logical_offsets.push_back(logical_base + i);
            result.text.append(raw.substr(i, 6));
            i += 6;
            continue;
          }
        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
          result.valid = false;
          result.bad_logical_offsets.push_back(logical_base + i);
          result.text.append(raw.substr(i, 6));
          i += 6;
          continue;
        }
        appendUtf8(cp, &result.text);
        i += consumed;
        continue;
      }
      case 'U': {
        uint32_t cp = 0;
        if (!readHex(raw, i + 2, 8, &cp) || cp > 0x10FFFFu ||
            (cp >= 0xD800u && cp <= 0xDFFFu)) {
          result.valid = false;
          result.bad_logical_offsets.push_back(logical_base + i);
          result.text.append(raw.substr(i, std::min<size_t>(10, raw.size() - i)));
          i += std::min<size_t>(2, raw.size() - i);
          continue;
        }
        appendUtf8(cp, &result.text);
        i += 10;
        continue;
      }
      default:
        result.valid = false;
        result.bad_logical_offsets.push_back(logical_base + i);
        result.text.push_back('\\');
        result.text.push_back(escaped);
        i += 2;
        continue;
    }
  }
  return result;
}

uint64_t mapLogicalToWire(const StageRecord& record, uint64_t logical_offset) {
  if (record.segments.empty()) {
    return 0;
  }
  for (const SegmentRef& segment : record.segments) {
    const uint64_t logical_end = segment.logical_start + segment.length;
    if (logical_offset < logical_end ||
        (logical_offset == logical_end && segment.seq == record.segment_count)) {
      return segment.wire_payload_offset + (logical_offset - segment.logical_start);
    }
  }
  const SegmentRef& last = record.segments.back();
  return last.wire_payload_offset + last.length;
}

ByteSpan makeSpan(const StageRecord& record, uint64_t begin, uint64_t end) {
  ByteSpan span;
  if (end <= begin) {
    return span;
  }
  span.valid = true;
  span.logical_start = begin;
  span.logical_end = end;
  span.wire_start = mapLogicalToWire(record, begin);
  span.wire_end = mapLogicalToWire(record, end - 1) + 1;
  return span;
}

std::optional<uint64_t> parseUnsigned(std::string_view text) {
  if (text.empty()) {
    return std::nullopt;
  }
  uint64_t value = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto result = std::from_chars(begin, end, value);
  if (result.ec != std::errc{} || result.ptr != end) {
    return std::nullopt;
  }
  return value;
}

std::string_view attrText(std::string_view line, const Attr& attr) {
  return line.substr(attr.value_begin, attr.value_end - attr.value_begin);
}

}  // namespace

Rectifier::Rectifier()
    : framer_([this](const PacketView& packet) { onPacket(packet); },
              [this](const FrameError& error) { onFrameError(error); }) {}

void Rectifier::reserveInputBytes(size_t bytes) {
  if (arena_.capacity() < bytes) {
    arena_.reserve(bytes);
  }
  const size_t expected_stages = std::max<size_t>(256, bytes / 4096);
  stages_.reserve(expected_stages);
  ordered_records_.reserve(expected_stages);
  findings_.reserve(256);
}

void Rectifier::feed(const uint8_t* data, size_t size) {
  framer_.feed(data, size);
}

void Rectifier::finish() {
  if (finished_) {
    return;
  }
  framer_.finish();
  for (auto& entry : stages_) {
    if (!entry.second.finalized) {
      finalizeStage(entry.second, true);
    }
  }
  ordered_records_.clear();
  ordered_records_.reserve(stages_.size());
  for (const auto& entry : stages_) {
    if (entry.second.record) {
      ordered_records_.push_back(entry.second.record.get());
    }
  }
  std::sort(ordered_records_.begin(), ordered_records_.end(),
            [](const StageRecord* left, const StageRecord* right) {
              if (left->time_start_ns != right->time_start_ns) {
                return left->time_start_ns < right->time_start_ns;
              }
              if (left->first_wire_offset != right->first_wire_offset) {
                return left->first_wire_offset < right->first_wire_offset;
              }
              return left->stage_id < right->stage_id;
            });
  std::sort(findings_.begin(), findings_.end(),
            [](const Finding& left, const Finding& right) {
              if (left.offset != right.offset) {
                return left.offset < right.offset;
              }
              if (left.kind != right.kind) {
                return left.kind < right.kind;
              }
              if (left.stage_id != right.stage_id) {
                return left.stage_id < right.stage_id;
              }
              return left.segment_seq < right.segment_seq;
            });
  finished_ = true;
}

void Rectifier::onFrameError(const FrameError& error) {
  Finding finding;
  finding.kind = error.kind;
  finding.offset = error.offset;
  finding.logical_offset = 0;
  finding.detail = error.detail;
  findings_.push_back(std::move(finding));
}

void Rectifier::onPacket(const PacketView& packet) {
  auto inserted = stages_.try_emplace(packet.stage_id, packet.stage_id);
  StageState& state = inserted.first->second;

  if (!state.has_segment_count) {
    state.has_segment_count = true;
    state.segment_count = packet.segment_count;
  } else if (state.segment_count != packet.segment_count) {
    Finding finding;
    finding.kind = "INCONSISTENT_SEGMENT_COUNT";
    finding.stage_id = packet.stage_id;
    finding.segment_seq = packet.segment_seq;
    finding.offset = packet.packet_offset;
    finding.detail = "packet total differs from the stage total already seen";
    findings_.push_back(std::move(finding));
    if (packet.segment_count > state.segment_count) {
      state.segment_count = packet.segment_count;
      if (state.finalized) {
        state.finalized = false;
        state.record.reset();
      }
    }
  }

  const size_t slot = static_cast<size_t>(packet.segment_seq - 1);
  if (state.present[slot]) {
    ++state.duplicate_segments;
    ++duplicate_segments_;
    const SegmentRef& existing = state.segments[slot];
    const bool same =
        existing.length == packet.payload.size() &&
        (packet.payload.empty() ||
         std::memcmp(arena_.data() + existing.arena_offset, packet.payload.data(),
                     packet.payload.size()) == 0);
    if (!same) {
      state.conflicting_duplicate = true;
      Finding finding;
      finding.kind = "CONFLICTING_DUPLICATE_SEGMENT";
      finding.stage_id = packet.stage_id;
      finding.segment_seq = packet.segment_seq;
      finding.offset = packet.packet_offset;
      finding.detail = "first arrival is authoritative; duplicate payload differs";
      findings_.push_back(std::move(finding));
    }
    if (state.record) {
      state.record->duplicate_segments = state.duplicate_segments;
      state.record->has_conflicting_duplicate = state.conflicting_duplicate;
    }
    return;
  }

  SegmentRef segment;
  segment.seq = packet.segment_seq;
  segment.arena_offset = arena_.size();
  segment.length = static_cast<uint32_t>(packet.payload.size());
  segment.wire_payload_offset = packet.payload_offset;
  segment.packet_offset = packet.packet_offset;
  segment.capture_time_ns = packet.capture_time_ns;
  arena_.insert(arena_.end(), packet.payload.begin(), packet.payload.end());
  state.segments[slot] = segment;
  state.present[slot] = true;
  ++state.received_segments;

  if (state.has_segment_count &&
      state.received_segments == state.segment_count) {
    finalizeStage(state, true);
  }
}

StageRecord Rectifier::parseStage(const StageState& state, bool emit_findings,
                                  std::vector<Finding>* findings) const {
  StageRecord record;
  record.stage_id = state.stage_id;
  record.segment_count = state.segment_count;
  record.received_segments = state.received_segments;
  record.duplicate_segments = state.duplicate_segments;
  record.has_conflicting_duplicate = state.conflicting_duplicate;

  uint64_t logical_cursor = 0;
  uint64_t max_capture = 0;
  for (uint16_t seq = 1; seq <= state.segment_count; ++seq) {
    const size_t index = static_cast<size_t>(seq - 1);
    if (!state.present[index]) {
      record.missing_segments.push_back(seq);
      continue;
    }
    SegmentRef segment = state.segments[index];
    segment.logical_start = logical_cursor;
    logical_cursor += segment.length;
    record.first_wire_offset = std::min(record.first_wire_offset,
                                        segment.wire_payload_offset);
    record.last_wire_offset = std::max(
        record.last_wire_offset, segment.wire_payload_offset + segment.length);
    record.deliverable_at_wire_offset =
        std::max(record.deliverable_at_wire_offset,
                 segment.wire_payload_offset + segment.length);
    max_capture = std::max(max_capture, segment.capture_time_ns);
    record.segments.push_back(segment);
  }
  record.has_all_segments = record.missing_segments.empty();
  record.deliverable_at_ns = max_capture;

  std::string logical;
  logical.reserve(static_cast<size_t>(logical_cursor));
  for (const SegmentRef& segment : record.segments) {
    if (segment.length != 0) {
      logical.append(arena_.data() + segment.arena_offset, segment.length);
    }
  }

  auto addFinding = [&](std::string kind, uint64_t logical_offset,
                        uint16_t segment_seq, std::string detail) {
    record.has_malformed_content = record.has_malformed_content ||
                                   kind == "MALFORMED_LINE" ||
                                   kind == "MALFORMED_ATTRIBUTE" ||
                                   kind == "MISSING_BEGIN" ||
                                   kind == "INVALID_TIME_RANGE";
    if (!emit_findings || findings == nullptr) {
      return;
    }
    Finding finding;
    finding.kind = std::move(kind);
    finding.stage_id = state.stage_id;
    finding.segment_seq = segment_seq;
    finding.offset = mapLogicalToWire(record, logical_offset);
    finding.logical_offset = logical_offset;
    finding.detail = std::move(detail);
    findings->push_back(std::move(finding));
  };

  auto validateSpan = [&](const ByteSpan& span) {
    if (!span.valid) {
      return std::string();
    }
    std::string raw;
    raw.reserve(static_cast<size_t>(span.logical_end - span.logical_start));
    for (const SegmentRef& segment : record.segments) {
      const uint64_t segment_end = segment.logical_start + segment.length;
      if (segment_end <= span.logical_start) {
        continue;
      }
      if (segment.logical_start >= span.logical_end) {
        break;
      }
      const uint64_t begin = std::max(span.logical_start, segment.logical_start);
      const uint64_t end = std::min(span.logical_end, segment_end);
      if (begin < end) {
        raw.append(arena_.data() + segment.arena_offset +
                       (begin - segment.logical_start),
                   static_cast<size_t>(end - begin));
      }
    }
    DecodeResult decoded = decodeEscaped(raw, span.logical_start);
    if (!decoded.valid) {
      record.has_illegal_escape = true;
      record.invalid_escape_count += decoded.bad_logical_offsets.size();
      for (uint64_t offset : decoded.bad_logical_offsets) {
        addFinding("ILLEGAL_ESCAPE", offset, 0,
                   "invalid escape sequence in string value");
      }
    }
    return decoded.text;
  };

  struct Run {
    size_t begin = 0;
    size_t end = 0;
    bool last = false;
  };
  std::vector<Run> runs;
  if (!record.segments.empty()) {
    size_t index = 0;
    while (index < record.segments.size()) {
      const SegmentRef& first = record.segments[index];
      size_t last_index = index;
      while (last_index + 1 < record.segments.size() &&
             record.segments[last_index + 1].seq ==
                 record.segments[last_index].seq + 1) {
        ++last_index;
      }
      const SegmentRef& last = record.segments[last_index];
      runs.push_back(Run{static_cast<size_t>(first.logical_start),
                         static_cast<size_t>(last.logical_start + last.length),
                         false});
      index = last_index + 1;
    }
    if (!runs.empty()) {
      runs.back().last = true;
    }
  }

  bool inside_stage = false;
  bool ended = false;
  for (const Run& run : runs) {
    size_t pos = run.begin;
    while (pos < run.end) {
      size_t newline = pos;
      while (newline < run.end && logical[newline] != '\n') {
        ++newline;
      }
      const bool has_newline = newline < run.end && logical[newline] == '\n';
      if (!has_newline && !run.last) {
        addFinding("TRUNCATED_ACROSS_GAP", pos, 0,
                   "line reaches a missing segment boundary");
        break;
      }
      const size_t line_begin = pos;
      size_t line_end = newline;
      if (line_end > line_begin && logical[line_end - 1] == '\r') {
        --line_end;
      }
      pos = has_newline ? newline + 1 : run.end;
      if (ended || line_end == line_begin) {
        continue;
      }
      const std::string_view line(logical.data() + line_begin,
                                  line_end - line_begin);
      if (line[0] == '#') {
        continue;
      }

      std::vector<size_t> malformed_offsets;
      const auto keywordAt = [&](std::string_view keyword) {
        return line.size() >= keyword.size() &&
               line.substr(0, keyword.size()) == keyword &&
               (line.size() == keyword.size() || line[keyword.size()] == ' ');
      };

      if (keywordAt("BEGIN")) {
        if (record.start_marker.present) {
          addFinding("DUPLICATE_BEGIN_MARKER", line_begin, 0,
                     "only the first BEGIN marker is authoritative");
          continue;
        }
        inside_stage = true;
        record.start_marker.present = true;
        record.start_marker.token =
            makeSpan(record, line_begin, line_begin + 5);
        record.start_marker.line =
            makeSpan(record, line_begin, line_end);
        const auto attrs = scanAttrs(line, 5, &malformed_offsets);
        bool saw_name = false;
        bool saw_time = false;
        for (const Attr& attr : attrs) {
          if (attr.key == "name" && attr.quoted) {
            saw_name = true;
            const ByteSpan span = makeSpan(
                record, line_begin + attr.value_begin,
                line_begin + attr.value_end);
            record.stage_name = validateSpan(span);
          } else if (attr.key == "time") {
            const auto value = parseUnsigned(attrText(line, attr));
            if (value.has_value()) {
              record.start_marker.time_ns = *value;
              saw_time = true;
            }
          }
        }
        if (!saw_name) {
          addFinding("MALFORMED_LINE", line_begin, 0,
                     "BEGIN marker has no quoted name");
        }
        if (!saw_time) {
          addFinding("MALFORMED_LINE", line_begin, 0,
                     "BEGIN marker has no valid time");
        }
        for (size_t offset : malformed_offsets) {
          addFinding("MALFORMED_ATTRIBUTE", line_begin + offset, 0,
                     "BEGIN attribute is not key=value");
        }
      } else if (keywordAt("FIELD")) {
        FieldSpan field;
        field.raw = makeSpan(record, line_begin, line_end);
        const auto attrs = scanAttrs(line, 5, &malformed_offsets);
        for (const Attr& attr : attrs) {
          if (attr.key == "name" && attr.quoted) {
            field.has_name = true;
            field.name = makeSpan(record, line_begin + attr.value_begin,
                                  line_begin + attr.value_end);
            (void)validateSpan(field.name);
          } else if (attr.key == "value" && attr.quoted) {
            field.has_value = true;
            field.value = makeSpan(record, line_begin + attr.value_begin,
                                   line_begin + attr.value_end);
            (void)validateSpan(field.value);
          } else if (attr.key == "unit" && attr.quoted) {
            field.has_unit = true;
            field.unit = makeSpan(record, line_begin + attr.value_begin,
                                  line_begin + attr.value_end);
            (void)validateSpan(field.unit);
          }
        }
        if (!field.has_name || !field.has_value) {
          addFinding("MALFORMED_LINE", line_begin, 0,
                     "FIELD requires quoted name and value attributes");
        }
        for (size_t offset : malformed_offsets) {
          addFinding("MALFORMED_ATTRIBUTE", line_begin + offset, 0,
                     "FIELD attribute is not key=value");
        }
        record.fields.push_back(field);
      } else if (keywordAt("END")) {
        if (!inside_stage) {
          addFinding("MALFORMED_LINE", line_begin, 0,
                     "END marker appears before BEGIN");
        }
        record.end_marker.present = true;
        record.end_marker.token = makeSpan(record, line_begin, line_begin + 3);
        record.end_marker.line = makeSpan(record, line_begin, line_end);
        const auto attrs = scanAttrs(line, 3, &malformed_offsets);
        bool saw_time = false;
        for (const Attr& attr : attrs) {
          if (attr.key == "time") {
            const auto value = parseUnsigned(attrText(line, attr));
            if (value.has_value()) {
              record.end_marker.time_ns = *value;
              saw_time = true;
            }
          }
        }
        if (!saw_time) {
          addFinding("MALFORMED_LINE", line_begin, 0,
                     "END marker has no valid time");
        }
        for (size_t offset : malformed_offsets) {
          addFinding("MALFORMED_ATTRIBUTE", line_begin + offset, 0,
                     "END attribute is not key=value");
        }
        ended = true;
      } else {
        addFinding("MALFORMED_LINE", line_begin, 0,
                   "line is not BEGIN, FIELD, END, or a comment");
      }
    }
  }

  record.has_end_marker = record.end_marker.present;
  if (!record.start_marker.present) {
    record.missing_begin_marker = 1;
    addFinding("MISSING_BEGIN", record.first_wire_offset, 0,
               "stage has no BEGIN marker");
  }

  if (!record.has_end_marker) {
    const uint64_t offset = record.start_marker.present
                                ? record.start_marker.token.wire_start
                                : record.first_wire_offset;
    if (emit_findings && findings != nullptr) {
      Finding finding;
      finding.kind = "UNCLOSED_STAGE";
      finding.stage_id = state.stage_id;
      finding.offset = offset;
      finding.logical_offset = 0;
      finding.detail = "no END marker; detected at wire offset " +
                       std::to_string(record.deliverable_at_wire_offset);
      findings->push_back(std::move(finding));
    }
  }

  for (uint16_t missing : record.missing_segments) {
    uint64_t offset = record.first_wire_offset;
    for (const SegmentRef& segment : record.segments) {
      if (segment.seq < missing) {
        offset = segment.wire_payload_offset + segment.length;
      } else {
        if (segment.seq > missing && segment.seq == record.segments.front().seq) {
          offset = segment.wire_payload_offset;
        }
        break;
      }
    }
    if (record.segments.empty()) {
      offset = 0;
    }
    if (emit_findings && findings != nullptr) {
      Finding finding;
      finding.kind = "MISSING_SEGMENT";
      finding.stage_id = state.stage_id;
      finding.segment_seq = missing;
      finding.offset = offset;
      finding.logical_offset = 0;
      finding.detail = "segment " + std::to_string(missing) + " of " +
                       std::to_string(record.segment_count) + " is absent";
      findings->push_back(std::move(finding));
    }
  }

  record.time_start_ns = record.start_marker.present
                             ? record.start_marker.time_ns
                             : record.first_wire_offset;
  record.time_end_ns = record.end_marker.present
                           ? record.end_marker.time_ns
                           : record.deliverable_at_ns;
  if (record.start_marker.present && record.end_marker.present &&
      record.time_end_ns < record.time_start_ns) {
    addFinding("INVALID_TIME_RANGE", record.start_marker.line.logical_start, 0,
               "END time precedes BEGIN time");
  }

  if (!record.has_all_segments) {
    record.status = StageStatus::MissingSegments;
  } else if (!record.has_end_marker) {
    record.status = StageStatus::Unclosed;
  } else if (record.has_malformed_content) {
    record.status = StageStatus::Malformed;
  } else if (record.has_illegal_escape) {
    record.status = StageStatus::InvalidEscape;
  } else {
    record.status = StageStatus::Complete;
  }
  return record;
}

void Rectifier::finalizeStage(StageState& state, bool emit_findings) {
  std::vector<Finding> local_findings;
  StageRecord record = parseStage(state, emit_findings, &local_findings);
  state.record = std::make_unique<StageRecord>(std::move(record));
  state.finalized = true;
  if (emit_findings) {
    findings_.insert(findings_.end(), local_findings.begin(),
                     local_findings.end());
  }
}

std::string Rectifier::copyLogicalRange(const StageRecord& record,
                                        uint64_t begin, uint64_t end) const {
  std::string out;
  if (end <= begin) {
    return out;
  }
  out.reserve(static_cast<size_t>(end - begin));
  for (const SegmentRef& segment : record.segments) {
    const uint64_t segment_end = segment.logical_start + segment.length;
    if (segment_end <= begin) {
      continue;
    }
    if (segment.logical_start >= end) {
      break;
    }
    const uint64_t lo = std::max(begin, segment.logical_start);
    const uint64_t hi = std::min(end, segment_end);
    if (lo < hi) {
      out.append(arena_.data() + segment.arena_offset +
                     (lo - segment.logical_start),
                 static_cast<size_t>(hi - lo));
    }
  }
  return out;
}

std::string Rectifier::decodeLogicalRange(const StageRecord& record,
                                          uint64_t begin, uint64_t end) const {
  const std::string raw = copyLogicalRange(record, begin, end);
  return decodeEscaped(raw, begin).text;
}

FieldValue Rectifier::materializeField(const StageRecord& record,
                                       const FieldSpan& span) const {
  FieldValue field;
  field.raw_span = span.raw;
  field.name_span = span.name;
  field.value_span = span.value;
  field.unit_span = span.unit;
  if (span.raw.valid) {
    field.raw = copyLogicalRange(record, span.raw.logical_start,
                                 span.raw.logical_end);
  }
  if (span.has_name && span.name.valid) {
    field.name = decodeLogicalRange(record, span.name.logical_start,
                                    span.name.logical_end);
  }
  if (span.has_value && span.value.valid) {
    field.value = decodeLogicalRange(record, span.value.logical_start,
                                     span.value.logical_end);
  }
  if (span.has_unit && span.unit.valid) {
    field.unit = decodeLogicalRange(record, span.unit.logical_start,
                                    span.unit.logical_end);
  }
  return field;
}

StageQuery Rectifier::query(uint64_t stage_id) const {
  StageQuery query;
  query.stage_id = stage_id;
  const auto found = stages_.find(stage_id);
  if (found == stages_.end()) {
    return query;
  }
  const StageState& state = found->second;
  StageRecord provisional;
  const StageRecord* record = nullptr;
  if (state.record) {
    record = state.record.get();
  } else {
    provisional = parseStage(state, false, nullptr);
    record = &provisional;
  }

  query.found = true;
  query.complete = state.finalized && record->status == StageStatus::Complete;
  query.stage_name = record->stage_name;
  query.status = record->status;
  query.segment_count = record->segment_count;
  query.received_segments = record->received_segments;
  query.has_all_segments = record->has_all_segments;
  query.has_end_marker = record->has_end_marker;
  query.has_illegal_escape = record->has_illegal_escape;
  query.duplicate_segments = record->duplicate_segments;
  query.time_start_ns = record->time_start_ns;
  query.time_end_ns = record->time_end_ns;
  query.start_marker = record->start_marker;
  query.end_marker = record->end_marker;
  query.missing_segments = record->missing_segments;
  query.fields.reserve(record->fields.size());
  for (const FieldSpan& span : record->fields) {
    query.fields.push_back(materializeField(*record, span));
  }
  return query;
}

size_t Rectifier::overlapCount() const {
  size_t overlaps = 0;
  uint64_t furthest_end = 0;
  bool first = true;
  for (const StageRecord* record : ordered_records_) {
    if (record->status != StageStatus::Complete) {
      continue;
    }
    if (!first && record->time_start_ns < furthest_end) {
      ++overlaps;
    }
    if (first || record->time_end_ns > furthest_end) {
      furthest_end = record->time_end_ns;
    }
    first = false;
  }
  return overlaps;
}

}  // namespace stageflow

