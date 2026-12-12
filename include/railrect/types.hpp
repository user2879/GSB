#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace railrect {

constexpr const char* kStatusOk = "OK";
constexpr const char* kStatusUnclosed = "UNCLOSED_COMMAND";
constexpr const char* kStatusBadEscape = "ILLEGAL_ESCAPE";
constexpr const char* kStatusBadSections = "INVALID_SECTION_LIST";

struct Section {
  std::string section_id;
  std::string line;
  std::string from_station;
  std::string to_station;
  std::int64_t start_m = 0;
  std::int64_t end_m = 0;
  int speed_kmh = -1;
  std::uint64_t offset = 0;
};

struct BlockInterval {
  std::string block_id;
  std::string line;
  std::string from_station;
  std::string to_station;
  std::int64_t start_m = 0;
  std::int64_t end_m = 0;
  std::string reason;
  std::uint64_t offset = 0;
};

struct Event {
  int seq = 0;
  std::string op;
  std::string target;
  std::string section_id;
  std::string field;
  std::string value;
  std::uint64_t offset = 0;
  bool applied = false;
  std::string message;
};

struct Finding {
  std::string category;
  std::string message;
  std::uint64_t offset = 0;
  std::uint64_t line_start = 0;
};

struct CommandRecord {
  std::uint64_t seq = 0;
  std::string command_id;
  std::string kind = "REVEAL";
  std::string category;
  std::string status = kStatusOk;
  std::string disposition;
  bool effective = false;
  bool needs_manual_review = false;

  std::uint64_t start_offset = 0;
  std::uint64_t end_offset = 0;
  std::uint64_t error_offset = 0;
  bool has_error_offset = false;

  int speed_kmh = -1;
  std::string note;
  int revision = 0;
  std::uint64_t final_source_seq = 0;

  std::vector<Section> sections;
  std::vector<BlockInterval> blocks;
  std::vector<Event> events;
  std::vector<Finding> findings;
};

struct LatencySample {
  std::uint64_t seq = 0;
  std::string command_id;
  std::string kind;
  std::uint64_t end_offset = 0;
  std::int64_t latency_ns = 0;
};

struct Metrics {
  std::uint64_t bytes = 0;
  double rectify_seconds = 0.0;
  double throughput_mib_per_s = 0.0;
  std::int64_t peak_rss_kib = 0;
  std::size_t latency_count = 0;
  std::int64_t p50_ns = 0;
  std::int64_t p95_ns = 0;
  std::int64_t p99_ns = 0;
  std::int64_t max_ns = 0;
};

}  // namespace railrect
