#include "railrect/output.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <cmath>
#include <map>
#include <sstream>

#include "railrect/codec.hpp"

namespace railrect {

namespace {

void write_json_string(std::ostream& out, const std::string& value) {
  out << '"' << jsonEscape(value) << '"';
}

void write_json_string_field(std::ostream& out, const char* key,
                             const std::string& value, bool comma = true) {
  out << '"' << key << "\":";
  write_json_string(out, value);
  if (comma) out << ',';
}

void write_json_uint_field(std::ostream& out, const char* key, std::uint64_t value,
                           bool comma = true) {
  out << '"' << key << "\":" << value;
  if (comma) out << ',';
}

void write_json_int_field(std::ostream& out, const char* key, std::int64_t value,
                          bool comma = true) {
  out << '"' << key << "\":" << value;
  if (comma) out << ',';
}

void write_json_bool_field(std::ostream& out, const char* key, bool value,
                           bool comma = true) {
  out << '"' << key << "\":" << (value ? "true" : "false");
  if (comma) out << ',';
}

void write_section_json(std::ostream& out, const Section& section, bool trailing_comma) {
  out << "{";
  write_json_string_field(out, "section_id", section.section_id);
  write_json_string_field(out, "line", section.line);
  write_json_string_field(out, "from_station", section.from_station);
  write_json_string_field(out, "to_station", section.to_station);
  write_json_int_field(out, "start_m", section.start_m);
  write_json_int_field(out, "end_m", section.end_m);
  if (section.speed_kmh < 0) {
    out << "\"speed_kmh\":null,";
  } else {
    write_json_int_field(out, "speed_kmh", section.speed_kmh);
  }
  write_json_uint_field(out, "offset", section.offset, false);
  out << "}";
  if (trailing_comma) out << ',';
}

void write_block_json(std::ostream& out, const BlockInterval& block, bool trailing_comma) {
  out << "{";
  write_json_string_field(out, "block_id", block.block_id);
  write_json_string_field(out, "line", block.line);
  write_json_string_field(out, "from_station", block.from_station);
  write_json_string_field(out, "to_station", block.to_station);
  write_json_int_field(out, "start_m", block.start_m);
  write_json_int_field(out, "end_m", block.end_m);
  write_json_string_field(out, "reason", block.reason, false);
  out << "}";
  if (trailing_comma) out << ',';
}

void write_event_json(std::ostream& out, const Event& event, bool trailing_comma) {
  out << "{";
  write_json_int_field(out, "seq", event.seq);
  write_json_string_field(out, "op", event.op);
  write_json_string_field(out, "target", event.target);
  write_json_string_field(out, "section_id", event.section_id);
  write_json_string_field(out, "field", event.field);
  write_json_string_field(out, "value", event.value);
  write_json_uint_field(out, "offset", event.offset);
  write_json_bool_field(out, "applied", event.applied);
  write_json_string_field(out, "message", event.message, false);
  out << "}";
  if (trailing_comma) out << ',';
}

void write_finding_json(std::ostream& out, const Finding& finding, bool trailing_comma) {
  out << "{";
  write_json_string_field(out, "category", finding.category);
  write_json_string_field(out, "message", finding.message);
  write_json_uint_field(out, "offset", finding.offset);
  write_json_uint_field(out, "line_start", finding.line_start, false);
  out << "}";
  if (trailing_comma) out << ',';
}

void write_command_json(std::ostream& out, const CommandRecord& command) {
  out << "{";
  write_json_uint_field(out, "seq", command.seq);
  write_json_string_field(out, "command_id", command.command_id);
  write_json_string_field(out, "kind", command.kind);
  write_json_string_field(out, "category", command.category);
  write_json_string_field(out, "status", command.status);
  write_json_string_field(out, "disposition", command.disposition);
  write_json_bool_field(out, "effective", command.effective);
  write_json_bool_field(out, "needs_manual_review", command.needs_manual_review);
  write_json_uint_field(out, "start_offset", command.start_offset);
  write_json_uint_field(out, "end_offset", command.end_offset);
  if (command.has_error_offset) {
    write_json_uint_field(out, "error_offset", command.error_offset);
  } else {
    out << "\"error_offset\":null,";
  }
  if (command.speed_kmh < 0) {
    out << "\"speed_kmh\":null,";
  } else {
    write_json_int_field(out, "speed_kmh", command.speed_kmh);
  }
  write_json_string_field(out, "note", command.note);
  write_json_int_field(out, "revision", command.revision);
  write_json_uint_field(out, "final_source_seq", command.final_source_seq);

  out << "\"sections\":[";
  for (std::size_t i = 0; i < command.sections.size(); ++i) {
    write_section_json(out, command.sections[i], i + 1 < command.sections.size());
  }
  out << "],";

  out << "\"block_intervals\":[";
  for (std::size_t i = 0; i < command.blocks.size(); ++i) {
    write_block_json(out, command.blocks[i], i + 1 < command.blocks.size());
  }
  out << "],";

  out << "\"events\":[";
  for (std::size_t i = 0; i < command.events.size(); ++i) {
    write_event_json(out, command.events[i], i + 1 < command.events.size());
  }
  out << "],";

  out << "\"findings\":[";
  for (std::size_t i = 0; i < command.findings.size(); ++i) {
    write_finding_json(out, command.findings[i], i + 1 < command.findings.size());
  }
  out << "]";
  out << "}";
}

void ensure_parent(const std::string& path) {
  std::filesystem::path file_path(path);
  if (file_path.has_parent_path()) {
    std::filesystem::create_directories(file_path.parent_path());
  }
}

std::map<std::string, std::uint64_t> count_by(const std::vector<CommandRecord>& commands,
                                              std::string (*selector)(const CommandRecord&)) {
  std::map<std::string, std::uint64_t> counts;
  for (const CommandRecord& command : commands) ++counts[selector(command)];
  return counts;
}

std::string status_selector(const CommandRecord& c) { return c.status; }
std::string kind_selector(const CommandRecord& c) { return c.kind; }
std::string disposition_selector(const CommandRecord& c) { return c.disposition; }

void write_count_map(std::ostream& out, const std::map<std::string, std::uint64_t>& counts) {
  out << '{';
  bool first = true;
  for (const auto& [key, value] : counts) {
    if (!first) out << ',';
    first = false;
    write_json_string(out, key);
    out << ':' << value;
  }
  out << '}';
}

}  // namespace

void write_command_ledger(const std::string& path,
                          const std::vector<CommandRecord>& commands) {
  ensure_parent(path);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  for (const CommandRecord& command : commands) {
    write_command_json(out, command);
    out << '\n';
  }
}

void write_dispatch_jsonl(const std::string& path,
                          const std::vector<CommandRecord>& commands) {
  ensure_parent(path);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  for (const CommandRecord& command : commands) {
    if (command.kind == "REVEAL" && command.status == kStatusOk && command.effective) {
      write_command_json(out, command);
      out << '\n';
    }
  }
}

void write_findings_jsonl(const std::string& path,
                          const std::vector<CommandRecord>& commands) {
  ensure_parent(path);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  for (const CommandRecord& command : commands) {
    for (const Finding& finding : command.findings) {
      if (finding.category != kStatusOk &&
          finding.category != "UNEXPECTED_LINE" &&
          finding.category != "COMMAND_ID_MISMATCH") {
        out << "{";
        write_json_uint_field(out, "seq", command.seq);
        write_json_string_field(out, "command_id", command.command_id);
        write_json_string_field(out, "category", finding.category);
        write_json_string_field(out, "message", finding.message);
        write_json_uint_field(out, "offset", finding.offset);
        write_json_uint_field(out, "line_start", finding.line_start, false);
        out << "}\n";
      }
    }
  }
}

void write_latencies_jsonl(const std::string& path,
                           const std::vector<LatencySample>& latencies) {
  ensure_parent(path);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  for (const LatencySample& sample : latencies) {
    out << "{";
    write_json_uint_field(out, "seq", sample.seq);
    write_json_string_field(out, "command_id", sample.command_id);
    write_json_string_field(out, "kind", sample.kind);
    write_json_uint_field(out, "end_offset", sample.end_offset);
    write_json_int_field(out, "latency_ns", sample.latency_ns, false);
    out << "}\n";
  }
}

void write_summary_json(const std::string& path, const std::string& mode,
                        const std::vector<CommandRecord>& commands,
                        const Metrics& metrics) {
  ensure_parent(path);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  std::uint64_t dispatch_count = 0;
  std::uint64_t manual_count = 0;
  std::uint64_t section_count = 0;
  std::uint64_t block_count = 0;
  for (const CommandRecord& command : commands) {
    if (command.kind == "REVEAL" && command.status == kStatusOk && command.effective) ++dispatch_count;
    if (command.needs_manual_review || command.status != kStatusOk) ++manual_count;
    section_count += command.sections.size();
    block_count += command.blocks.size();
  }

  out << "{\n";
  out << "  \"mode\":"; write_json_string(out, mode); out << ",\n";
  out << "  \"total_commands\":" << commands.size() << ",\n";
  out << "  \"dispatch_count\":" << dispatch_count << ",\n";
  out << "  \"manual_review_count\":" << manual_count << ",\n";
  out << "  \"section_count\":" << section_count << ",\n";
  out << "  \"block_interval_count\":" << block_count << ",\n";
  out << "  \"status_counts\":"; write_count_map(out, count_by(commands, status_selector)); out << ",\n";
  out << "  \"kind_counts\":"; write_count_map(out, count_by(commands, kind_selector)); out << ",\n";
  out << "  \"disposition_counts\":"; write_count_map(out, count_by(commands, disposition_selector)); out << ",\n";
  out << "  \"metrics\":{\n";
  out << "    \"bytes\":" << metrics.bytes << ",\n";
  out << "    \"rectify_seconds\":" << std::fixed << std::setprecision(6) << metrics.rectify_seconds << ",\n";
  out << "    \"throughput_mib_per_s\":" << std::fixed << std::setprecision(3) << metrics.throughput_mib_per_s << ",\n";
  out << "    \"peak_rss_kib\":" << metrics.peak_rss_kib << ",\n";
  out << "    \"latency_count\":" << metrics.latency_count << ",\n";
  out << "    \"latency_p50_ns\":" << metrics.p50_ns << ",\n";
  out << "    \"latency_p95_ns\":" << metrics.p95_ns << ",\n";
  out << "    \"latency_p99_ns\":" << metrics.p99_ns << ",\n";
  out << "    \"latency_max_ns\":" << metrics.max_ns << "\n";
  out << "  }\n";
  out << "}\n";
}

void write_dispatch_text(const std::string& path,
                         const std::vector<CommandRecord>& commands) {
  ensure_parent(path);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << "列车运行揭示当班可下达清单（RailReveal/1 整流结果）\n";
  out << "============================================================\n";
  for (const CommandRecord& command : commands) {
    if (!(command.kind == "REVEAL" && command.status == kStatusOk && command.effective)) continue;
    out << "\n[" << command.command_id << "] " << command.category;
    if (command.speed_kmh >= 0) out << "  限速 " << command.speed_kmh << " km/h";
    out << "\n";
    if (!command.sections.empty()) {
      out << "  生效区段：\n";
      for (const Section& section : command.sections) {
        out << "    - " << section.line << ' ' << section.from_station << " → "
            << section.to_station << " " << formatMileageKPlusM(section.start_m)
            << "～" << formatMileageKPlusM(section.end_m)
            << "（" << section.start_m << "–" << section.end_m << " m，"
            << section.speed_kmh << " km/h）\n";
      }
    } else {
      out << "  生效区段：无（仅头部命令，显式保留处置结论）\n";
    }
    if (!command.blocks.empty()) {
      out << "  封锁区间：\n";
      for (const BlockInterval& block : command.blocks) {
        out << "    - " << block.line << ' ' << block.from_station << " → "
            << block.to_station << " " << formatMileageKPlusM(block.start_m)
            << "～" << formatMileageKPlusM(block.end_m)
            << "（" << block.start_m << "–" << block.end_m << " m）";
        if (!block.reason.empty()) out << " 原因：" << block.reason;
        out << "\n";
      }
    }
    if (!command.note.empty()) out << "  备注：" << command.note << "\n";
  }
  out << "\n共 " << std::count_if(commands.begin(), commands.end(),
      [](const CommandRecord& c) {
        return c.kind == "REVEAL" && c.status == kStatusOk && c.effective;
      }) << " 条可下达命令。\n";
}

void write_manual_review_text(const std::string& path,
                              const std::vector<CommandRecord>& commands) {
  ensure_parent(path);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << "需线下向调度中心核实的命令\n";
  out << "============================================\n";
  bool any = false;
  for (const CommandRecord& command : commands) {
    if (!command.needs_manual_review && command.status == kStatusOk) continue;
    any = true;
    out << "\nseq=" << command.seq << " id=" << command.command_id
        << " status=" << command.status << " disposition=" << command.disposition
        << " offset=" << command.start_offset << '\n';
    if (command.has_error_offset) out << "  定位字节：" << command.error_offset << '\n';
    for (const Finding& finding : command.findings) {
      out << "  - [" << finding.category << "] " << finding.message
          << " @byte " << finding.offset << '\n';
    }
    for (const Event& event : command.events) {
      if (!event.applied) {
        out << "  - 未生效事件 " << event.op << " target=" << event.target
            << " field=" << event.field << " value=" << event.value << "："
            << event.message << '\n';
      }
    }
  }
  if (!any) out << "无。\n";
}

std::int64_t read_peak_rss_kib() {
  std::ifstream status("/proc/self/status", std::ios::binary);
  std::string line;
  while (std::getline(status, line)) {
    if (line.rfind("VmHWM:", 0) == 0) {
      std::istringstream iss(line.substr(6));
      std::int64_t value = 0;
      iss >> value;
      return value;
    }
  }
  return 0;
}

std::int64_t percentile_nearest_rank(std::vector<std::int64_t> values, double quantile) {
  if (values.empty()) return 0;
  std::sort(values.begin(), values.end());
  double rank = quantile * static_cast<double>(values.size());
  std::size_t index = static_cast<std::size_t>(std::ceil(rank)) - 1;
  if (index >= values.size()) index = values.size() - 1;
  return values[index];
}

}  // namespace railrect
