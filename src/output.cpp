#include "stageflow/output.hpp"

#include <fstream>
#include <iomanip>
#include <ostream>
#include <sstream>
#include <stdexcept>

namespace stageflow {
namespace {

void writeSpan(std::ostream& out, const ByteSpan& span) {
  out << "{\"valid\":" << (span.valid ? "true" : "false")
      << ",\"logical_start\":" << span.logical_start
      << ",\"logical_end\":" << span.logical_end
      << ",\"wire_start\":" << span.wire_start
      << ",\"wire_end\":" << span.wire_end << '}';
}

void writeMarker(std::ostream& out, const MarkerSpan& marker) {
  out << "{\"present\":" << (marker.present ? "true" : "false")
      << ",\"time_ns\":" << marker.time_ns << ",\"token\":";
  writeSpan(out, marker.token);
  out << ",\"line\":";
  writeSpan(out, marker.line);
  out << '}';
}

void writeMissing(std::ostream& out, const std::vector<uint16_t>& missing) {
  out << '[';
  for (size_t i = 0; i < missing.size(); ++i) {
    if (i != 0) {
      out << ',';
    }
    out << missing[i];
  }
  out << ']';
}

std::ofstream openOutput(const std::string& path) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("cannot open output file: " + path);
  }
  return out;
}

}  // namespace

std::string jsonEscape(std::string_view value) {
  std::string out;
  out.reserve(value.size() + 16);
  static const char hex[] = "0123456789abcdef";
  for (const unsigned char c : value) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20u) {
          out += "\\u00";
          out.push_back(hex[(c >> 4u) & 0x0Fu]);
          out.push_back(hex[c & 0x0Fu]);
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}

std::string peakRssKiB() {
  std::ifstream status("/proc/self/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.rfind("VmHWM:", 0) == 0) {
      std::istringstream values(line.substr(6));
      std::string number;
      values >> number;
      return number;
    }
  }
  return "0";
}

void writeRecords(const std::string& path, const Rectifier& rectifier) {
  std::ofstream out = openOutput(path);
  for (const StageRecord* record : rectifier.orderedRecords()) {
    out << "{\"stage_id\":" << record->stage_id << ",\"stage_name\":\""
        << jsonEscape(record->stage_name) << "\",\"status\":\""
        << stageStatusName(record->status) << "\",\"complete\":"
        << (record->status == StageStatus::Complete ? "true" : "false")
        << ",\"has_all_segments\":"
        << (record->has_all_segments ? "true" : "false")
        << ",\"has_end_marker\":"
        << (record->has_end_marker ? "true" : "false")
        << ",\"has_illegal_escape\":"
        << (record->has_illegal_escape ? "true" : "false")
        << ",\"has_malformed_content\":"
        << (record->has_malformed_content ? "true" : "false")
        << ",\"has_conflicting_duplicate\":"
        << (record->has_conflicting_duplicate ? "true" : "false")
        << ",\"segment_count\":" << record->segment_count
        << ",\"received_segments\":" << record->received_segments
        << ",\"missing_segments\":";
    writeMissing(out, record->missing_segments);
    out << ",\"duplicate_segments\":" << record->duplicate_segments
        << ",\"invalid_escape_count\":" << record->invalid_escape_count
        << ",\"missing_begin_marker\":" << record->missing_begin_marker
        << ",\"first_wire_offset\":" << record->first_wire_offset
        << ",\"last_wire_offset\":" << record->last_wire_offset
        << ",\"deliverable_at_ns\":" << record->deliverable_at_ns
        << ",\"deliverable_at_wire_offset\":"
        << record->deliverable_at_wire_offset
        << ",\"time_range\":{\"start_ns\":" << record->time_start_ns
        << ",\"end_ns\":" << record->time_end_ns << "},\"start_marker\":";
    writeMarker(out, record->start_marker);
    out << ",\"end_marker\":";
    writeMarker(out, record->end_marker);
    out << ",\"fields\":[";
    for (size_t i = 0; i < record->fields.size(); ++i) {
      if (i != 0) {
        out << ',';
      }
      const FieldValue field = rectifier.materializeField(*record,
                                                           record->fields[i]);
      out << "{\"name\":\"" << jsonEscape(field.name) << "\",\"value\":\""
          << jsonEscape(field.value) << "\",\"unit\":\""
          << jsonEscape(field.unit) << "\",\"raw\":\""
          << jsonEscape(field.raw) << "\",\"raw_span\":";
      writeSpan(out, field.raw_span);
      out << ",\"name_span\":";
      writeSpan(out, field.name_span);
      out << ",\"value_span\":";
      writeSpan(out, field.value_span);
      out << ",\"unit_span\":";
      writeSpan(out, field.unit_span);
      out << '}';
    }
    out << "]}\n";
  }
  if (!out) {
    throw std::runtime_error("failed while writing records: " + path);
  }
}

void writeTimeline(const std::string& path, const Rectifier& rectifier) {
  std::ofstream out = openOutput(path);
  for (const StageRecord* record : rectifier.orderedRecords()) {
    const uint64_t start_wire = record->start_marker.present
                                    ? record->start_marker.token.wire_start
                                    : record->first_wire_offset;
    const uint64_t end_wire = record->end_marker.present
                                  ? record->end_marker.token.wire_end
                                  : record->deliverable_at_wire_offset;
    out << "{\"stage_id\":" << record->stage_id << ",\"stage_name\":\""
        << jsonEscape(record->stage_name) << "\",\"status\":\""
        << stageStatusName(record->status) << "\",\"complete\":"
        << (record->status == StageStatus::Complete ? "true" : "false")
        << ",\"start_ns\":" << record->time_start_ns
        << ",\"end_ns\":" << record->time_end_ns
        << ",\"start_wire\":" << start_wire << ",\"end_wire\":" << end_wire
        << ",\"missing_segments\":";
    writeMissing(out, record->missing_segments);
    out << ",\"duplicate_segments\":" << record->duplicate_segments
        << ",\"has_end_marker\":"
        << (record->has_end_marker ? "true" : "false") << "}\n";
  }
  if (!out) {
    throw std::runtime_error("failed while writing timeline: " + path);
  }
}

void writeFindings(const std::string& path, const Rectifier& rectifier) {
  std::ofstream out = openOutput(path);
  for (const Finding& finding : rectifier.findings()) {
    out << "{\"kind\":\"" << jsonEscape(finding.kind)
        << "\",\"stage_id\":" << finding.stage_id
        << ",\"segment_seq\":" << finding.segment_seq
        << ",\"offset\":" << finding.offset
        << ",\"logical_offset\":" << finding.logical_offset
        << ",\"detail\":\"" << jsonEscape(finding.detail) << "\"}\n";
  }
  if (!out) {
    throw std::runtime_error("failed while writing findings: " + path);
  }
}

void writeSummary(const std::string& path, const Rectifier& rectifier,
                  const RunSummary& summary) {
  uint64_t complete = 0;
  uint64_t missing = 0;
  uint64_t unclosed = 0;
  uint64_t invalid_escape = 0;
  uint64_t malformed = 0;
  uint64_t fields = 0;
  uint64_t duplicate_segments = 0;
  for (const StageRecord* record : rectifier.orderedRecords()) {
    switch (record->status) {
      case StageStatus::Complete:
        ++complete;
        break;
      case StageStatus::MissingSegments:
        ++missing;
        break;
      case StageStatus::Unclosed:
        ++unclosed;
        break;
      case StageStatus::InvalidEscape:
        ++invalid_escape;
        break;
      case StageStatus::Malformed:
        ++malformed;
        break;
    }
    fields += record->fields.size();
    duplicate_segments += record->duplicate_segments;
  }
  const double mib = static_cast<double>(summary.input_bytes) / (1024.0 * 1024.0);
  const double throughput =
      summary.elapsed_seconds > 0.0 ? mib / summary.elapsed_seconds : 0.0;

  std::ofstream out = openOutput(path);
  out << std::fixed << std::setprecision(6)
      << "{\"input_bytes\":" << summary.input_bytes
      << ",\"input_mib\":" << mib
      << ",\"elapsed_seconds\":" << summary.elapsed_seconds
      << ",\"throughput_mib_s\":" << throughput
      << ",\"peak_rss_kib\":" << summary.peak_rss_kib
      << ",\"arrival_mode\":\"" << jsonEscape(summary.arrival_mode) << "\""
      << ",\"stage_count\":" << rectifier.orderedRecords().size()
      << ",\"complete\":" << complete << ",\"missing_segments\":" << missing
      << ",\"unclosed\":" << unclosed
      << ",\"invalid_escape\":" << invalid_escape
      << ",\"malformed\":" << malformed << ",\"field_count\":" << fields
      << ",\"duplicate_segments\":" << duplicate_segments
      << ",\"finding_count\":" << rectifier.findings().size()
      << ",\"overlapping_complete_stages\":" << rectifier.overlapCount()
      << ",\"arena_bytes\":" << rectifier.arenaBytes() << "}\n";
  if (!out) {
    throw std::runtime_error("failed while writing summary: " + path);
  }
}

void writeQuery(std::ostream& out, const StageQuery& query) {
  out << "{\"found\":" << (query.found ? "true" : "false")
      << ",\"stage_id\":" << query.stage_id;
  if (!query.found) {
    out << "}\n";
    return;
  }
  out << ",\"complete\":" << (query.complete ? "true" : "false")
      << ",\"status\":\"" << stageStatusName(query.status)
      << "\",\"stage_name\":\"" << jsonEscape(query.stage_name)
      << "\",\"segment_count\":" << query.segment_count
      << ",\"received_segments\":" << query.received_segments
      << ",\"has_all_segments\":"
      << (query.has_all_segments ? "true" : "false")
      << ",\"has_end_marker\":" << (query.has_end_marker ? "true" : "false")
      << ",\"has_illegal_escape\":"
      << (query.has_illegal_escape ? "true" : "false")
      << ",\"duplicate_segments\":" << query.duplicate_segments
      << ",\"missing_segments\":";
  writeMissing(out, query.missing_segments);
  out << ",\"time_range\":{\"start_ns\":" << query.time_start_ns
      << ",\"end_ns\":" << query.time_end_ns << "},\"start_marker\":";
  writeMarker(out, query.start_marker);
  out << ",\"end_marker\":";
  writeMarker(out, query.end_marker);
  out << ",\"fields\":[";
  for (size_t i = 0; i < query.fields.size(); ++i) {
    if (i != 0) {
      out << ',';
    }
    const FieldValue& field = query.fields[i];
    out << "{\"name\":\"" << jsonEscape(field.name) << "\",\"value\":\""
        << jsonEscape(field.value) << "\",\"unit\":\""
        << jsonEscape(field.unit) << "\",\"raw\":\""
        << jsonEscape(field.raw) << "\",\"raw_span\":";
    writeSpan(out, field.raw_span);
    out << ",\"name_span\":";
    writeSpan(out, field.name_span);
    out << ",\"value_span\":";
    writeSpan(out, field.value_span);
    out << ",\"unit_span\":";
    writeSpan(out, field.unit_span);
    out << '}';
  }
  out << "]}\n";
}

}  // namespace stageflow

