#include "specfmt/engine.hpp"
#include "specfmt/format.hpp"
#include "specfmt/utf8.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;

void print_usage() {
  std::cout
      << "SpecimenField/1 UTF-8 batch validator\n\n"
      << "Usage:\n"
      << "  specfmt validate --out DIR [options] INPUT...\n"
      << "  specfmt query --results DIR --batch NAME --record N\n"
      << "  specfmt export --results DIR [--format tsv|jsonl] [--batch NAME]\n"
      << "                  [--limit N] [--output FILE]\n"
      << "  specfmt verify --results DIR --expected DIR [--ignore-batch]\n\n"
      << "Validate options:\n"
      << "  --input PATH           Add an input file or directory (repeatable).\n"
      << "  --out DIR              Output directory.\n"
      << "  --chunk-size SIZE      Feed size, e.g. 4096, 4KiB, 4MiB (default 4MiB;\n"
      << "                         internal slots are capped at 16MiB).\n"
      << "  --endian be|le         Frame length byte order (default be).\n"
      << "  --length-mode total|body  Length includes its 4-byte prefix (default total).\n"
      << "  --tag-mode numeric|ascii  Numeric tags 1..4 or tags S/L/N/C (default numeric).\n"
      << "  --max-frame SIZE       Maximum text bytes in one field (default 512MiB).\n"
      << "  --write-rejects        Materialize rejects.tsv (off by default; query\n"
      << "                         and export remain the canonical rejection view).\n"
      << "  --no-rejects           Explicitly keep rejects.tsv off.\n\n"
      << "Public record numbers are 1-based. Field offsets are 0-based byte offsets\n"
      << "within the field text. Results use the compact-v2 record stream plus\n"
      << "a sparse index; query does not rescan the archive.\n";
}

bool take_value(int argc, char** argv, int& i, std::string_view option,
                std::string& value, std::string& error) {
  if (i + 1 >= argc) {
    error = std::string(option) + " requires a value";
    return false;
  }
  value = argv[++i];
  return true;
}

bool parse_validate_args(int argc, char** argv, specfmt::EngineOptions& options,
                         std::string& out_dir,
                         std::vector<std::string>& input_paths,
                         std::string& error) {
  bool have_out = false;
  for (int i = 2; i < argc; ++i) {
    std::string arg = argv[i];
    std::string value;
    if (arg == "--help" || arg == "-h") {
      print_usage();
      std::exit(0);
    } else if (arg == "--input" || arg == "-i") {
      if (!take_value(argc, argv, i, arg, value, error)) return false;
      input_paths.push_back(value);
    } else if (arg.rfind("--input=", 0) == 0) {
      input_paths.push_back(arg.substr(8));
    } else if (arg == "--out" || arg == "-o") {
      if (!take_value(argc, argv, i, arg, value, error)) return false;
      out_dir = value;
      have_out = true;
    } else if (arg.rfind("--out=", 0) == 0) {
      out_dir = arg.substr(6);
      have_out = true;
    } else if (arg == "--chunk-size") {
      if (!take_value(argc, argv, i, arg, value, error)) return false;
      std::uint64_t parsed = 0;
      if (!specfmt::parse_byte_size(value, parsed) || parsed == 0 ||
          parsed > (1ull << 32)) {
        error = "invalid --chunk-size: " + value;
        return false;
      }
      options.chunk_size = static_cast<std::size_t>(parsed);
    } else if (arg.rfind("--chunk-size=", 0) == 0) {
      value = arg.substr(13);
      std::uint64_t parsed = 0;
      if (!specfmt::parse_byte_size(value, parsed) || parsed == 0 ||
          parsed > (1ull << 32)) {
        error = "invalid --chunk-size: " + value;
        return false;
      }
      options.chunk_size = static_cast<std::size_t>(parsed);
    } else if (arg == "--endian") {
      if (!take_value(argc, argv, i, arg, value, error)) return false;
      if (value == "be" || value == "big") {
        options.length_endian = specfmt::LengthEndian::big;
      } else if (value == "le" || value == "little") {
        options.length_endian = specfmt::LengthEndian::little;
      } else {
        error = "--endian expects be or le";
        return false;
      }
    } else if (arg == "--length-mode") {
      if (!take_value(argc, argv, i, arg, value, error)) return false;
      if (value == "total") {
        options.length_mode = specfmt::LengthMode::total;
      } else if (value == "body") {
        options.length_mode = specfmt::LengthMode::body;
      } else {
        error = "--length-mode expects total or body";
        return false;
      }
    } else if (arg == "--tag-mode") {
      if (!take_value(argc, argv, i, arg, value, error)) return false;
      if (value == "numeric") {
        options.tag_mode = specfmt::TagMode::numeric;
      } else if (value == "ascii") {
        options.tag_mode = specfmt::TagMode::ascii;
      } else {
        error = "--tag-mode expects numeric or ascii";
        return false;
      }
    } else if (arg == "--max-frame") {
      if (!take_value(argc, argv, i, arg, value, error)) return false;
      std::uint64_t parsed = 0;
      if (!specfmt::parse_byte_size(value, parsed) || parsed == 0 ||
          parsed > std::numeric_limits<std::uint32_t>::max()) {
        error = "invalid --max-frame: " + value;
        return false;
      }
      options.max_frame_bytes = static_cast<std::uint32_t>(parsed);
    } else if (arg == "--no-rejects") {
      options.write_rejects = false;
    } else if (arg == "--write-rejects") {
      options.write_rejects = true;
    } else if (!arg.empty() && arg[0] == '-') {
      error = "unknown validate option: " + arg;
      return false;
    } else {
      input_paths.push_back(arg);
    }
  }
  if (!have_out || out_dir.empty()) {
    error = "validate requires --out DIR";
    return false;
  }
  if (input_paths.empty()) {
    error = "validate requires at least one input file or directory";
    return false;
  }
  return true;
}

struct BatchTableEntry {
  std::uint32_t id = 0;
  std::string name;
  std::string path;
  std::uint64_t first_global_no = 0;
  std::uint64_t records = 0;
};

std::vector<std::string> split_tabs(const std::string& line) {
  std::vector<std::string> columns;
  std::size_t start = 0;
  for (;;) {
    const std::size_t tab = line.find('\t', start);
    if (tab == std::string::npos) {
      columns.push_back(line.substr(start));
      break;
    }
    columns.push_back(line.substr(start, tab - start));
    start = tab + 1;
  }
  return columns;
}

bool load_batches(const fs::path& results, std::vector<BatchTableEntry>& batches,
                  std::string& error) {
  std::ifstream in(results / "batches.tsv");
  if (!in) {
    error = "cannot read " + (results / "batches.tsv").string();
    return false;
  }
  std::string line;
  if (!std::getline(in, line)) {
    error = "empty batches.tsv";
    return false;
  }
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    std::vector<std::string> c = split_tabs(line);
    if (c.size() < 6) {
      error = "malformed batches.tsv row";
      return false;
    }
    try {
      BatchTableEntry entry;
      entry.id = static_cast<std::uint32_t>(std::stoul(c[0]));
      entry.name = c[1];
      entry.path = c[2];
      entry.first_global_no = std::stoull(c[4]);
      entry.records = std::stoull(c[5]);
      batches.push_back(std::move(entry));
    } catch (const std::exception&) {
      error = "non-numeric value in batches.tsv";
      return false;
    }
  }
  return true;
}

bool read_exact_at(int fd, std::uint64_t offset, void* data, std::size_t size) {
  auto* p = static_cast<std::uint8_t*>(data);
  while (size != 0) {
    const ssize_t n = ::pread(fd, p, size, static_cast<off_t>(offset));
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    p += n;
    size -= static_cast<std::size_t>(n);
    offset += static_cast<std::uint64_t>(n);
  }
  return true;
}

struct ResultFile {
  int fd = -1;
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;
  std::uint64_t record_count = 0;
  std::uint32_t batch_count = 0;

  ~ResultFile() {
    if (data != nullptr && size != 0) ::munmap(const_cast<std::uint8_t*>(data), size);
    if (fd >= 0) ::close(fd);
  }
};

bool open_results(const fs::path& dir, ResultFile& result, std::string& error) {
  const std::string path = (dir / "records.bin").string();
  result.fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (result.fd < 0) {
    error = "cannot open " + path + ": " + std::strerror(errno);
    return false;
  }
  std::uint8_t header[specfmt::kResultHeaderSize];
  if (!read_exact_at(result.fd, 0, header, sizeof(header))) {
    error = "cannot read result header";
    return false;
  }
  std::uint32_t version = 0;
  std::uint32_t row_size = 0;
  if (!specfmt::decode_result_header(header, version, row_size,
                                     result.record_count,
                                     result.batch_count)) {
    error = "records.bin has an unsupported header";
    return false;
  }
  struct stat st {};
  if (::fstat(result.fd, &st) != 0 || st.st_size < (off_t)specfmt::kResultHeaderSize) {
    error = "cannot stat records.bin";
    return false;
  }
  result.size = static_cast<std::size_t>(st.st_size);
  void* mapping = ::mmap(nullptr, result.size, PROT_READ, MAP_PRIVATE, result.fd, 0);
  if (mapping == MAP_FAILED) {
    error = "cannot map records.bin";
    return false;
  }
  result.data = static_cast<const std::uint8_t*>(mapping);
  ::close(result.fd);
  result.fd = -1;
  return true;
}

std::uint32_t read_le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t read_le64(const std::uint8_t* p) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  }
  return value;
}

struct RecordIndex {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;
  std::uint32_t interval = specfmt::kRecordIndexInterval;
  std::uint64_t entries = 0;
  std::uint64_t record_count = 0;

  ~RecordIndex() {
    if (data != nullptr && size != 0) ::munmap(const_cast<std::uint8_t*>(data), size);
  }
};

bool open_record_index(const fs::path& dir, RecordIndex& index, std::string& error) {
  const std::string path = (dir / "record_index.bin").string();
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    error = "cannot open " + path + ": " + std::strerror(errno);
    return false;
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0 || st.st_size < (off_t)specfmt::kRecordIndexHeaderSize) {
    ::close(fd);
    error = "invalid record_index.bin";
    return false;
  }
  index.size = static_cast<std::size_t>(st.st_size);
  void* mapping = ::mmap(nullptr, index.size, PROT_READ, MAP_PRIVATE, fd, 0);
  ::close(fd);
  if (mapping == MAP_FAILED) {
    error = "cannot map record_index.bin";
    return false;
  }
  index.data = static_cast<const std::uint8_t*>(mapping);
  if (std::memcmp(index.data, "SPFIDX01", 8) != 0 || read_le32(index.data + 8) != 1) {
    error = "unsupported record_index.bin version";
    return false;
  }
  index.interval = read_le32(index.data + 12);
  index.entries = read_le64(index.data + 16);
  index.record_count = read_le32(index.data + 24);
  if (index.interval == 0 ||
      specfmt::kRecordIndexHeaderSize + index.entries * specfmt::kRecordIndexEntrySize >
          index.size) {
    error = "corrupt record_index.bin";
    return false;
  }
  return true;
}

bool decode_at(const ResultFile& results, std::size_t offset, std::uint64_t global_no,
               specfmt::RecordResult& record, std::size_t& consumed) {
  if (offset >= results.size) return false;
  if (!specfmt::decode_compact_record(results.data + offset,
                                      results.size - offset, consumed, record)) {
    return false;
  }
  record.global_index = static_cast<std::uint32_t>(global_no - 1);
  return true;
}

bool locate_record(const ResultFile& results, const RecordIndex& index,
                   std::uint64_t global_no, std::size_t& offset, std::string& error) {
  if (global_no == 0 || global_no > results.record_count) {
    error = "record number outside the result stream";
    return false;
  }
  std::uint64_t block = (global_no - 1) / index.interval;
  std::uint64_t start_global = 1;
  offset = specfmt::kResultHeaderSize;
  if (block < index.entries) {
    const std::uint8_t* entry =
        index.data + specfmt::kRecordIndexHeaderSize +
        block * specfmt::kRecordIndexEntrySize;
    offset = static_cast<std::size_t>(read_le64(entry));
    start_global = static_cast<std::uint64_t>(read_le32(entry + 8)) + 1;
  } else if (index.entries != 0) {
    const std::uint8_t* entry =
        index.data + specfmt::kRecordIndexHeaderSize +
        (index.entries - 1) * specfmt::kRecordIndexEntrySize;
    offset = static_cast<std::size_t>(read_le64(entry));
    start_global = static_cast<std::uint64_t>(read_le32(entry + 8)) + 1;
  }
  if (start_global > global_no) {
    offset = specfmt::kResultHeaderSize;
    start_global = 1;
  }
  while (start_global < global_no) {
    specfmt::RecordResult skipped;
    std::size_t consumed = 0;
    if (!decode_at(results, offset, start_global, skipped, consumed)) {
      error = "cannot decode compact result stream";
      return false;
    }
    offset += consumed;
    ++start_global;
  }
  return true;
}

std::string tsv_escape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 4);
  for (char c : text) {
    out.push_back((c == '\t' || c == '\n' || c == '\r') ? ' ' : c);
  }
  return out;
}

void print_record_json(std::ostream& out, const BatchTableEntry& batch,
                       std::uint64_t record_no, std::uint64_t global_no,
                       const specfmt::RecordResult& record) {
  bool complete = record.status == specfmt::RecordStatus::complete;
  bool all_valid = complete;
  int invalid_count = 0;
  int empty_count = 0;
  for (int i = 0; i < specfmt::kFieldCount; ++i) {
    if (record.fields[i].verdict == specfmt::Verdict::invalid) {
      ++invalid_count;
      all_valid = false;
    }
    if (record.fields[i].boundary == specfmt::Boundary::empty) ++empty_count;
  }
  const char* business = !complete ? "unfinished_draft"
                                   : (invalid_count == 0 ? "indexable" : "rejected");
  out << "{\n";
  out << "  \"batch_id\": " << batch.id << ",\n";
  out << "  \"batch\": \"" << specfmt::json_escape(batch.name) << "\",\n";
  out << "  \"record_no\": " << record_no << ",\n";
  out << "  \"global_record_no\": " << global_no << ",\n";
  out << "  \"record_status\": \""
      << specfmt::record_status_name(record.status) << "\",\n";
  out << "  \"business_state\": \"" << business << "\",\n";
  out << "  \"indexable\": " << (all_valid ? "true" : "false") << ",\n";
  out << "  \"invalid_field_count\": " << invalid_count << ",\n";
  out << "  \"empty_field_count\": " << empty_count << ",\n";
  out << "  \"fields\": [\n";
  for (int i = 0; i < specfmt::kFieldCount; ++i) {
    const specfmt::FieldResult& field = record.fields[i];
    const std::uint8_t id = static_cast<std::uint8_t>(i + 1);
    const bool invalid = field.verdict == specfmt::Verdict::invalid;
    const bool empty = field.boundary == specfmt::Boundary::empty;
    out << "    {\"field_id\": " << static_cast<unsigned>(id)
        << ", \"field\": \"" << specfmt::field_id_name(id)
        << "\", \"field_zh\": \"" << specfmt::field_name_zh(id)
        << "\", \"verdict\": \"" << specfmt::verdict_name(field.verdict)
        << "\", \"boundary\": \"" << specfmt::boundary_name(field.boundary)
        << "\", \"length\": " << field.length
        << ", \"is_empty\": " << (empty ? "true" : "false")
        << ", \"indexable\": "
        << (field.verdict == specfmt::Verdict::valid ? "true" : "false")
        << ", \"category\": ";
    if (invalid) {
      out << '"'
          << specfmt::category_name(static_cast<specfmt::Category>(field.category))
          << '"';
    } else {
      out << "null";
    }
    out << ", \"first_invalid_offset\": ";
    if (invalid) {
      out << field.offset;
    } else {
      out << "null";
    }
    out << '}';
    if (i + 1 != specfmt::kFieldCount) out << ',';
    out << '\n';
  }
  out << "  ]\n";
  out << "}\n";
}

int command_query(int argc, char** argv) {
  std::string results;
  std::string batch_name;
  std::uint64_t record_no = 0;
  std::string error;
  for (int i = 2; i < argc; ++i) {
    std::string arg = argv[i];
    std::string value;
    if (arg == "--results" || arg == "-r") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      results = value;
    } else if (arg.rfind("--results=", 0) == 0) {
      results = arg.substr(10);
    } else if (arg == "--batch" || arg == "-b") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      batch_name = value;
    } else if (arg.rfind("--batch=", 0) == 0) {
      batch_name = arg.substr(8);
    } else if (arg == "--record" || arg == "-n") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      try {
        record_no = std::stoull(value);
      } catch (const std::exception&) {
        error = "invalid --record";
      }
    } else if (arg.rfind("--record=", 0) == 0) {
      try {
        record_no = std::stoull(arg.substr(9));
      } catch (const std::exception&) {
        error = "invalid --record";
      }
    } else if (arg == "--help" || arg == "-h") {
      print_usage();
      return 0;
    } else {
      error = "unknown query option: " + arg;
    }
    if (!error.empty()) break;
  }
  if (!error.empty()) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  if (results.empty() || batch_name.empty() || record_no == 0) {
    std::cerr << "specfmt: query requires --results, --batch and a 1-based --record\n";
    return 2;
  }

  std::vector<BatchTableEntry> batches;
  if (!load_batches(results, batches, error)) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  const BatchTableEntry* selected = nullptr;
  for (const auto& batch : batches) {
    if (batch.name == batch_name) {
      selected = &batch;
      break;
    }
  }
  if (selected == nullptr) {
    std::cerr << "specfmt: unknown batch: " << batch_name << '\n';
    return 3;
  }
  if (record_no > selected->records) {
    std::cerr << "specfmt: record " << record_no << " is outside batch "
              << batch_name << " (1.." << selected->records << ")\n";
    return 3;
  }

  ResultFile result;
  if (!open_results(results, result, error)) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  const std::uint64_t global_no = selected->first_global_no + record_no - 1;
  if (global_no == 0 || global_no > result.record_count) {
    std::cerr << "specfmt: result index is inconsistent with batches.tsv\n";
    return 2;
  }
  RecordIndex index;
  if (!open_record_index(results, index, error)) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  std::size_t offset = 0;
  if (!locate_record(result, index, global_no, offset, error)) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  specfmt::RecordResult record;
  std::size_t consumed = 0;
  if (!decode_at(result, offset, global_no, record, consumed)) {
    std::cerr << "specfmt: record locator mismatch; results index is corrupt\n";
    return 2;
  }
  record.batch_id = selected->id;
  record.record_in_batch = static_cast<std::uint32_t>(record_no - 1);
  print_record_json(std::cout, *selected, record_no, global_no, record);
  return 0;
}

std::string tsv_record_row(const BatchTableEntry& batch, std::uint64_t global_no,
                           const specfmt::RecordResult& record) {
  bool complete = record.status == specfmt::RecordStatus::complete;
  bool all_valid = complete;
  for (const auto& field : record.fields) {
    if (field.verdict != specfmt::Verdict::valid) all_valid = false;
  }
  std::ostringstream out;
  out << global_no << '\t' << tsv_escape(batch.name) << '\t'
      << (record.record_in_batch + 1) << '\t'
      << specfmt::record_status_name(record.status) << '\t'
      << (all_valid ? 1 : 0);
  for (int i = 0; i < specfmt::kFieldCount; ++i) {
    const specfmt::FieldResult& field = record.fields[i];
    out << '\t' << specfmt::field_id_name(static_cast<std::uint8_t>(i + 1))
        << '\t' << specfmt::verdict_name(field.verdict) << '\t'
        << specfmt::boundary_name(field.boundary) << '\t'
        << (field.verdict == specfmt::Verdict::invalid
                ? specfmt::category_name(static_cast<specfmt::Category>(field.category))
                : "none")
        << '\t'
        << (field.verdict == specfmt::Verdict::invalid ? std::to_string(field.offset)
                                                       : std::string("."))
        << '\t' << field.length;
  }
  out << '\n';
  return out.str();
}

const BatchTableEntry* batch_for_global(const std::vector<BatchTableEntry>& batches,
                                        std::uint64_t global_no) {
  for (const auto& batch : batches) {
    if (batch.records == 0) continue;
    if (global_no >= batch.first_global_no &&
        global_no < batch.first_global_no + batch.records) {
      return &batch;
    }
  }
  return nullptr;
}

int command_export(int argc, char** argv) {
  std::string results;
  std::string format = "tsv";
  std::string output_path;
  std::string only_batch;
  std::uint64_t limit = std::numeric_limits<std::uint64_t>::max();
  std::string error;
  for (int i = 2; i < argc; ++i) {
    std::string arg = argv[i];
    std::string value;
    if (arg == "--results" || arg == "-r") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      results = value;
    } else if (arg.rfind("--results=", 0) == 0) {
      results = arg.substr(10);
    } else if (arg == "--format") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      format = value;
    } else if (arg == "--output" || arg == "-o") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      output_path = value;
    } else if (arg == "--batch" || arg == "-b") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      only_batch = value;
    } else if (arg == "--limit") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      try {
        limit = std::stoull(value);
      } catch (const std::exception&) {
        error = "invalid --limit";
      }
    } else if (arg == "--help" || arg == "-h") {
      print_usage();
      return 0;
    } else {
      error = "unknown export option: " + arg;
    }
    if (!error.empty()) break;
  }
  if (!error.empty() || results.empty()) {
    if (error.empty()) error = "export requires --results DIR";
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  if (format != "tsv" && format != "jsonl") {
    std::cerr << "specfmt: --format expects tsv or jsonl\n";
    return 2;
  }

  std::vector<BatchTableEntry> batches;
  if (!load_batches(results, batches, error)) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  const BatchTableEntry* selected = nullptr;
  if (!only_batch.empty()) {
    for (const auto& batch : batches) {
      if (batch.name == only_batch) {
        selected = &batch;
        break;
      }
    }
    if (selected == nullptr) {
      std::cerr << "specfmt: unknown batch: " << only_batch << '\n';
      return 3;
    }
  }

  ResultFile result;
  if (!open_results(results, result, error)) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  RecordIndex index;
  if (!open_record_index(results, index, error)) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  std::ofstream file_out;
  std::ostream* out = &std::cout;
  if (!output_path.empty()) {
    file_out.open(output_path, std::ios::binary | std::ios::trunc);
    if (!file_out) {
      std::cerr << "specfmt: cannot create " << output_path << '\n';
      return 2;
    }
    out = &file_out;
  }
  if (format == "tsv") {
    *out << "global_record_no\tbatch\trecord_no\trecord_status\tindexable";
    for (const char* id : {"species", "locality", "notes", "collector"}) {
      *out << '\t' << id << "_field_id\t" << id << "_verdict\t" << id
           << "_boundary\t" << id << "_category\t" << id << "_offset\t" << id
           << "_length";
    }
    *out << '\n';
  }

  std::uint64_t emitted = 0;
  std::uint64_t start_global = selected ? selected->first_global_no : 1;
  const std::uint64_t available = selected ? selected->records : result.record_count;
  const std::uint64_t emit_count = std::min(available, limit);
  std::size_t offset = 0;
  if (emit_count != 0 && !locate_record(result, index, start_global, offset, error)) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  for (std::uint64_t i = 0; i < emit_count; ++i) {
    const std::uint64_t global_no = start_global + i;
    specfmt::RecordResult record;
    std::size_t consumed = 0;
    if (!decode_at(result, offset, global_no, record, consumed)) {
      std::cerr << "specfmt: invalid record row " << global_no << '\n';
      return 2;
    }
    offset += consumed;
    const BatchTableEntry* batch = selected ? selected : batch_for_global(batches, global_no);
    if (batch == nullptr) {
      std::cerr << "specfmt: global record is not covered by batches.tsv\n";
      return 2;
    }
    record.batch_id = batch->id;
    record.record_in_batch = static_cast<std::uint32_t>(global_no - batch->first_global_no);
    if (format == "tsv") {
      *out << tsv_record_row(*batch, global_no, record);
    } else {
      print_record_json(*out, *batch, record.record_in_batch + 1, global_no, record);
    }
    ++emitted;
  }
  return 0;
}

bool rows_equal(const specfmt::RecordResult& a, const specfmt::RecordResult& b,
                bool ignore_batch) {
  if (a.global_index != b.global_index || a.status != b.status ||
      a.missing_mask != b.missing_mask ||
      a.complete_fields != b.complete_fields) {
    return false;
  }
  if (!ignore_batch &&
      (a.batch_id != b.batch_id || a.record_in_batch != b.record_in_batch)) {
    return false;
  }
  for (int i = 0; i < specfmt::kFieldCount; ++i) {
    const auto& x = a.fields[i];
    const auto& y = b.fields[i];
    if (x.verdict != y.verdict || x.boundary != y.boundary ||
        x.category != y.category || x.length != y.length || x.offset != y.offset) {
      return false;
    }
  }
  return true;
}

int command_verify(int argc, char** argv) {
  std::string results;
  std::string expected;
  bool ignore_batch = false;
  std::string error;
  for (int i = 2; i < argc; ++i) {
    std::string arg = argv[i];
    std::string value;
    if (arg == "--results" || arg == "-r") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      results = value;
    } else if (arg.rfind("--results=", 0) == 0) {
      results = arg.substr(10);
    } else if (arg == "--expected" || arg == "-e") {
      if (!take_value(argc, argv, i, arg, value, error)) break;
      expected = value;
    } else if (arg.rfind("--expected=", 0) == 0) {
      expected = arg.substr(11);
    } else if (arg == "--ignore-batch") {
      ignore_batch = true;
    } else if (arg == "--help" || arg == "-h") {
      print_usage();
      return 0;
    } else {
      error = "unknown verify option: " + arg;
    }
    if (!error.empty()) break;
  }
  if (!error.empty() || results.empty() || expected.empty()) {
    if (error.empty()) error = "verify requires --results and --expected";
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  ResultFile left;
  ResultFile right;
  if (!open_results(results, left, error) || !open_results(expected, right, error)) {
    std::cerr << "specfmt: " << error << '\n';
    return 2;
  }
  if (left.record_count != right.record_count) {
    std::cerr << "specfmt: record count mismatch: " << left.record_count
              << " vs " << right.record_count << '\n';
    return 1;
  }
  std::size_t left_offset = specfmt::kResultHeaderSize;
  std::size_t right_offset = specfmt::kResultHeaderSize;
  for (std::uint64_t i = 0; i < left.record_count; ++i) {
    specfmt::RecordResult a;
    specfmt::RecordResult b;
    std::size_t left_used = 0;
    std::size_t right_used = 0;
    if (!decode_at(left, left_offset, i + 1, a, left_used) ||
        !decode_at(right, right_offset, i + 1, b, right_used)) {
      std::cerr << "specfmt: failed to read record row " << i << '\n';
      return 2;
    }
    left_offset += left_used;
    right_offset += right_used;
    if (!rows_equal(a, b, ignore_batch)) {
      std::cerr << "specfmt: first mismatch at global record " << (i + 1)
                << '\n';
      return 1;
    }
  }
  std::cout << "VERIFY_OK records=" << left.record_count
            << " mode=compact-fields"
            << (ignore_batch ? "-ignore-batch" : "") << '\n';
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);
  if (argc < 2) {
    print_usage();
    return 2;
  }
  const std::string command = argv[1];
  if (command == "query") return command_query(argc, argv);
  if (command == "export") return command_export(argc, argv);
  if (command == "verify") return command_verify(argc, argv);
  if (command == "validate" || command == "check") {
    specfmt::EngineOptions options;
    std::string out_dir;
    std::vector<std::string> input_paths;
    std::string error;
    if (!parse_validate_args(argc, argv, options, out_dir, input_paths, error)) {
      std::cerr << "specfmt: " << error << '\n';
      return 2;
    }
    std::vector<specfmt::InputFile> inputs;
    if (!specfmt::discover_inputs(input_paths, inputs, error)) {
      std::cerr << "specfmt: " << error << '\n';
      return 2;
    }
    specfmt::RunSummary summary;
    if (!specfmt::run_validation(inputs, out_dir, options, summary, error)) {
      std::cerr << "specfmt: " << error << '\n';
      return 2;
    }
    std::cout << std::fixed << std::setprecision(3)
              << "SPFMT ok batches=" << inputs.size()
              << " bytes=" << summary.input_bytes
              << " records=" << summary.records
              << " invalid_fields=" << summary.invalid_fields
              << " unfinished_records=" << summary.unfinished_records
              << " mib_s=" << summary.throughput_mib_s
              << " peak_rss_mib="
              << (static_cast<double>(summary.peak_rss_kib) / 1024.0)
              << " out=" << out_dir << '\n';
    return 0;
  }
  if (command == "--help" || command == "-h" || command == "help") {
    print_usage();
    return 0;
  }
  std::cerr << "specfmt: unknown command: " << command << '\n';
  return 2;
}
