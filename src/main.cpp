#include "foldrecode/batch.hpp"
#include "foldrecode/json.hpp"
#include "foldrecode/recode.hpp"
#include "foldrecode/report.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace foldrecode;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
  std::string input;
  std::string output_dir = "out";
  std::string json_path;
  std::string reference_path;
  std::string reference_dir;
  uint64_t iterations = 9;
  uint64_t warmup = 2;
  uint64_t diagnostic_cap = 4096;
  bool quiet = false;
  bool self_check = false;
  bool no_reference = false;
  bool keep_going = true;
};

struct DiagnosticBudget {
  uint64_t limit = 4096;
  uint64_t used = 0;
  bool take() {
    if (used >= limit) return false;
    ++used;
    return true;
  }
};

struct TimedSample {
  uint64_t ns = 0;
  uint64_t rss_after = 0;
};

struct GroupKey {
  uint32_t width = 0;
  uint32_t out_width = 0;
  uint64_t length = 0;
  bool operator<(const GroupKey& o) const {
    if (width != o.width) return width < o.width;
    if (out_width != o.out_width) return out_width < o.out_width;
    return length < o.length;
  }
};

struct GroupAccum {
  std::vector<uint64_t> samples;
  uint64_t rss_peak = 0;
  uint64_t rss_incremental_peak = 0;
  uint64_t output_bytes = 0;
  uint32_t columns = 0;
};

struct BatchReport {
  std::vector<ColumnReport> columns;
  std::map<GroupKey, GroupAccum> groups;
  std::vector<std::string> global_errors;
  bool structural_error = false;
  bool reference_mismatch = false;
  bool io_error = false;
  uint64_t total_unmapped = 0;
  uint64_t total_differences = 0;
  uint64_t total_positions = 0;
  uint64_t valid_columns = 0;
  uint64_t invalid_columns = 0;
  double load_ms = 0;
  double process_ms = 0;
  double total_ms = 0;
  uint64_t peak_rss = 0;
};

class MappedRegion {
 public:
  MappedRegion() = default;
  ~MappedRegion() { reset(); }
  MappedRegion(const MappedRegion&) = delete;
  MappedRegion& operator=(const MappedRegion&) = delete;
  MappedRegion(MappedRegion&& o) noexcept { *this = std::move(o); }
  MappedRegion& operator=(MappedRegion&& o) noexcept {
    if (this != &o) {
      reset();
      fd_ = o.fd_;
      base_ = o.base_;
      map_len_ = o.map_len_;
      data_ = o.data_;
      len_ = o.len_;
      o.fd_ = -1;
      o.base_ = nullptr;
      o.map_len_ = 0;
      o.data_ = nullptr;
      o.len_ = 0;
    }
    return *this;
  }

  bool open(const std::string& path, uint64_t offset, uint64_t len,
            std::string* error) {
    reset();
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
      if (error) *error = "cannot open " + path + ": " + std::strerror(errno);
      return false;
    }
    long page = ::sysconf(_SC_PAGESIZE);
    if (page <= 0) page = 4096;
    uint64_t aligned = offset & ~static_cast<uint64_t>(page - 1);
    uint64_t delta = offset - aligned;
    uint64_t map_len = len + delta;
    if (map_len == 0) map_len = 1;
    void* base = ::mmap(nullptr, static_cast<size_t>(map_len), PROT_READ,
                        MAP_PRIVATE, fd, static_cast<off_t>(aligned));
    if (base == MAP_FAILED) {
      if (error) *error = "mmap failed for " + path + ": " + std::strerror(errno);
      ::close(fd);
      return false;
    }
    fd_ = fd;
    base_ = base;
    map_len_ = map_len;
    data_ = static_cast<const uint8_t*>(base) + delta;
    len_ = len;
    return true;
  }

  void reset() {
    if (base_ && base_ != MAP_FAILED) ::munmap(base_, static_cast<size_t>(map_len_));
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    base_ = nullptr;
    map_len_ = 0;
    data_ = nullptr;
    len_ = 0;
  }

  const uint8_t* data() const { return data_; }
  uint64_t size() const { return len_; }
  bool valid() const { return data_ != nullptr; }

 private:
  int fd_ = -1;
  void* base_ = nullptr;
  size_t map_len_ = 0;
  const uint8_t* data_ = nullptr;
  uint64_t len_ = 0;
};

uint32_t load_le(const uint8_t* p, uint32_t w) {
  switch (w) {
    case 1: return *p;
    case 2: {
      uint16_t v;
      std::memcpy(&v, p, 2);
      return v;
    }
    case 4: {
      uint32_t v;
      std::memcpy(&v, p, 4);
      return v;
    }
    default: return 0;
  }
}

void reclaim_allocator_memory() {
#if defined(__GLIBC__)
  ::malloc_trim(0);
#endif
}

class CodeSet {
 public:
  void build(uint32_t width, std::vector<uint32_t> codes) {
    width_ = width;
    codes_ = std::move(codes);
    sorted_ = codes_;
    std::sort(sorted_.begin(), sorted_.end());
    sorted_.erase(std::unique(sorted_.begin(), sorted_.end()), sorted_.end());
    if (sorted_.empty()) {
      mode_ = Mode::Sorted;
      return;
    }
    uint32_t lo = sorted_.front();
    uint32_t hi = sorted_.back();
    uint64_t span = static_cast<uint64_t>(hi) - lo + 1;
    uint64_t bitmap_limit = width == 4 ? (1ull << 23) : (1ull << width * 8);
    if (span <= bitmap_limit && span <= (1ull << 32)) {
      mode_ = Mode::Bitmap;
      base_ = lo;
      span_ = static_cast<uint32_t>(span);
      bits_.assign(static_cast<size_t>(span), 0);
      for (uint32_t c : sorted_) bits_[c - base_] = 1;
    } else {
      mode_ = Mode::Sorted;
    }
  }

  bool contains(uint32_t code) const {
    if (mode_ == Mode::Bitmap) {
      uint32_t idx = code - base_;
      return idx < span_ && bits_[idx] != 0;
    }
    return std::binary_search(sorted_.begin(), sorted_.end(), code);
  }

  const std::vector<uint32_t>& sorted() const { return sorted_; }
  bool empty() const { return sorted_.empty(); }

 private:
  enum class Mode { Bitmap, Sorted };
  uint32_t width_ = 0;
  uint32_t base_ = 0;
  uint32_t span_ = 0;
  std::vector<uint8_t> bits_;
  std::vector<uint32_t> codes_;
  std::vector<uint32_t> sorted_;
  Mode mode_ = Mode::Sorted;
};

std::string sanitize_id(const std::string& id) {
  std::string out;
  out.reserve(id.size() + 8);
  for (char c : id) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
      out.push_back(c);
    } else {
      out.push_back('_');
    }
  }
  if (out.empty()) out = "column";
  return out;
}

void print_error(const std::string& code, const ColumnSpec& spec,
                 const std::string& message) {
  std::cerr << "[" << code << "] column=" << spec.id
            << " index=" << spec.column_index << ": " << message << "\n";
}

void add_column_diagnostic(ColumnReport* report, DiagnosticBudget* budget,
                           const std::string& code, const std::string& message) {
  if (budget->take()) {
    DiagnosticRecord rec;
    rec.kind = "column";
    rec.code = code;
    rec.column_id = report->id;
    rec.column_index = report->column_index;
    rec.message = message;
    report->unmapped_sample.clear();
    // Column records are serialized from error_code/message directly; no
    // separate vector is needed.  Consuming budget here keeps the batch-wide
    // record ceiling honest.
    report->difference_omitted += 0;
  } else {
    // The column itself is still reported even when the record budget is full;
    // its oversized detail lists are counted as omitted.
  }
}

void append_position(ColumnReport* report, DiagnosticBudget* budget,
                     uint64_t position, uint32_t code) {
  if (budget->take()) {
    report->unmapped_sample.push_back({position, code});
  } else {
    ++report->unmapped_omitted;
  }
}

void append_missing_code(ColumnReport* report, DiagnosticBudget* budget,
                         uint32_t code) {
  if (budget->take()) {
    report->missing_codes_sample.push_back(code);
  } else {
    ++report->missing_codes_omitted;
  }
}

void append_difference(ColumnReport* report, DiagnosticBudget* budget,
                       uint64_t position) {
  if (budget->take()) {
    report->difference_sample.push_back(position);
  } else {
    ++report->difference_omitted;
  }
}

uint64_t write_output_file(const std::string& path, const uint8_t* data,
                           uint64_t bytes, std::string* error) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot create " + path;
    return 0;
  }
  out.write(reinterpret_cast<const char*>(data),
            static_cast<std::streamsize>(bytes));
  if (!out) {
    if (error) *error = "write failed for " + path;
    return 0;
  }
  return bytes;
}

bool file_exists(const std::string& path) {
  struct stat st {};
  return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

uint64_t file_size_of(const std::string& path, bool* ok) {
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    *ok = false;
    return 0;
  }
  *ok = true;
  return static_cast<uint64_t>(st.st_size);
}

std::vector<MapEntry> sorted_mapping(const std::vector<MapEntry>& mapping) {
  std::vector<MapEntry> sorted = mapping;
  std::sort(sorted.begin(), sorted.end(),
            [](const MapEntry& a, const MapEntry& b) {
              return a.old_code < b.old_code;
            });
  return sorted;
}

ColumnReport process_column(const ColumnSpec& spec, const Options& opt,
                            const std::string& out_dir,
                            DiagnosticBudget* budget, BatchReport* batch) {
  ColumnReport r;
  r.id = spec.id;
  r.column_index = spec.column_index;
  r.length = spec.length;
  r.width = spec.width;
  r.out_width = spec.effective_out_width();

  auto structural_fail = [&](const std::string& code,
                             const std::string& message) {
    r.status = code == kMapEntryMissing ? ColumnStatus::MapEntryMissing
                                        : ColumnStatus::ColumnMismatch;
    r.error_code = code;
    r.message = message;
    print_error(code, spec, message);
    add_column_diagnostic(&r, budget, code, message);
    batch->structural_error = true;
    ++batch->invalid_columns;
  };

  if (spec.header_mismatch) {
    structural_fail(spec.header_error_code.empty() ? kColumnMismatch
                                                   : spec.header_error_code,
                    spec.header_message.empty() ? "header/data mismatch"
                                                : spec.header_message);
    return r;
  }
  if (!valid_width(spec.width) || !valid_width(spec.effective_out_width()) ||
      spec.length == 0) {
    structural_fail(kColumnMismatch, "invalid length or code width");
    return r;
  }

  MappedRegion payload;
  std::string map_error;
  if (!payload.open(spec.payload_path, spec.payload_offset,
                    spec.expected_payload_bytes(), &map_error)) {
    structural_fail(kColumnMismatch, map_error);
    return r;
  }

  CodeSet dictionary;
  dictionary.build(spec.width, spec.dictionary);
  if (dictionary.empty()) {
    structural_fail(kColumnMismatch,
                    "dictionary is empty but the column declares data");
    return r;
  }

  // Header/dictionary versus actual data-byte validation.
  const uint8_t* src = payload.data();
  for (uint64_t i = 0; i < spec.length; ++i) {
    uint32_t code = load_le(src + i * spec.width, spec.width);
    if (!dictionary.contains(code)) {
      structural_fail(kColumnMismatch,
                      "data code " + std::to_string(code) + " at position " +
                          std::to_string(i) + " is not in the dictionary");
      return r;
    }
  }

  Recoder recoder;
  BuildError build = Recoder::build(spec, &recoder);
  if (!build.ok) {
    structural_fail(build.code.empty() ? kColumnMismatch : build.code,
                    build.message);
    return r;
  }
  // Mapping validation uses temporary hash sets.  Return those pages before
  // establishing the steady-state working-set baseline.
  reclaim_allocator_memory();
  // The lookup structure is immutable steady state.  Measure per-call
  // workspace above this baseline: input payload pages are caller-owned data,
  // while output and worker stacks are attributable to the recoding call.
  const uint64_t rss_before_kernel = current_rss_bytes();
  r.map_kind = recoder.kind();
  r.rss_steady_baseline_bytes = rss_before_kernel;

  // A column-wide output buffer is intentional: the kernel contract is a
  // compact output buffer, and the CLI streams it to disk once per column.
  const uint64_t out_bytes = spec.output_bytes();
  std::vector<uint8_t> output(static_cast<size_t>(out_bytes));
  uint64_t rss_peak = current_rss_bytes();
  const uint64_t iterations = std::max<uint64_t>(opt.iterations, 1);
  for (uint64_t i = 0; i < opt.warmup; ++i) {
    recoder.apply(src, spec.length, output.data());
  }
  // The warmed steady state performs no allocation.  Sampling RSS once after
  // warm-up leaves the timed loop free of /proc I/O that would otherwise
  // perturb the following call on microsecond-scale columns.
  rss_peak = std::max(rss_peak, current_rss_bytes());

  std::vector<uint64_t> samples;
  samples.reserve(static_cast<size_t>(iterations));
  for (uint64_t i = 0; i < iterations; ++i) {
    auto t0 = Clock::now();
    recoder.apply(src, spec.length, output.data());
    auto t1 = Clock::now();
    uint64_t ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    samples.push_back(ns);
  }
  rss_peak = std::max(rss_peak, current_rss_bytes());
  r.rss_peak_bytes = rss_peak;
  r.rss_incremental_peak_bytes =
      rss_peak > rss_before_kernel ? rss_peak - rss_before_kernel : 0;

  r.call_samples_ns = samples;
  TimingSummary ts = summarize_ns(samples);
  r.calls = ts.calls;
  r.time_median_ns = ts.median_ns;
  r.time_p95_ns = ts.p95_ns;
  r.time_p99_ns = ts.p99_ns;
  r.time_max_ns = ts.max_ns;

  const std::vector<MapEntry> sorted = sorted_mapping(spec.mapping);
  const bool empty_map = spec.mapping.empty();
  const bool full_coverage = !empty_map && spec.mapping.size() == spec.dictionary.size();

  // Build the dictionary-minus-mapping set used for explicit unmapped
  // positions and the missing-old-code list.
  std::vector<uint32_t> mapped_old;
  mapped_old.reserve(spec.mapping.size());
  for (const auto& e : spec.mapping) mapped_old.push_back(e.old_code);
  std::sort(mapped_old.begin(), mapped_old.end());
  std::vector<uint32_t> missing_codes;
  if (!empty_map) {
    std::vector<uint32_t> dict_sorted = spec.dictionary;
    std::sort(dict_sorted.begin(), dict_sorted.end());
    std::set_difference(dict_sorted.begin(), dict_sorted.end(),
                        mapped_old.begin(), mapped_old.end(),
                        std::back_inserter(missing_codes));
  }
  r.missing_code_total = missing_codes.size();
  for (uint32_t code : missing_codes) append_missing_code(&r, budget, code);

  CodeSet unmapped_set;
  if (!empty_map && !full_coverage) {
    unmapped_set.build(spec.width, missing_codes);
  }

  // Full scan for unmapped positions.  This is outside the timed apply and
  // still counts every position even when the diagnostic budget is exhausted.
  if (!empty_map && !full_coverage) {
    for (uint64_t i = 0; i < spec.length; ++i) {
      uint32_t code = load_le(src + i * spec.width, spec.width);
      if (unmapped_set.contains(code)) {
        ++r.unmapped_positions;
        append_position(&r, budget, i, code);
      }
    }
  }

  r.mapped_positions = spec.length - r.unmapped_positions;

  // Reference comparison / independent self-check.
  r.reference_present = false;
  if (!opt.no_reference && !spec.reference_path.empty()) {
    bool ok = false;
    uint64_t ref_size = file_size_of(spec.reference_path, &ok);
    uint64_t ref_bytes = spec.reference_bytes ? spec.reference_bytes : out_bytes;
    if (ok && spec.reference_offset + ref_bytes <= ref_size) {
      MappedRegion ref;
      std::string ref_error;
      if (ref.open(spec.reference_path, spec.reference_offset, ref_bytes,
                   &ref_error)) {
        r.reference_present = true;
        const uint8_t* expected = ref.data();
        // Count element positions (not bytes) with a bounded diagnostic pass.
        uint64_t elem_diff = 0;
        for (uint64_t i = 0; i < spec.length; ++i) {
          bool same = true;
          for (uint32_t b = 0; b < spec.effective_out_width(); ++b) {
            uint64_t off = i * spec.effective_out_width() + b;
            if (output[static_cast<size_t>(off)] != expected[off]) {
              same = false;
              break;
            }
          }
          if (!same) {
            ++elem_diff;
            append_difference(&r, budget, i);
          }
        }
        r.difference_positions = elem_diff;
      } else {
        r.message = "reference could not be mapped: " + ref_error;
      }
    } else {
      r.message = "reference file is missing or too short";
    }
  } else if (opt.self_check) {
    r.self_check_present = true;
    uint64_t diff = 0;
    for (uint64_t i = 0; i < spec.length; ++i) {
      uint32_t code = load_le(src + i * spec.width, spec.width);
      uint32_t expected = code;
      if (!empty_map) {
        bool found = false;
        uint32_t target = reference_lookup(sorted, code, &found);
        if (found) expected = target;
      }
      uint32_t actual = load_le(output.data() + i * spec.effective_out_width(),
                                spec.effective_out_width());
      if (actual != expected) {
        ++diff;
        append_difference(&r, budget, i);
      }
    }
    r.self_check_differences = diff;
    r.difference_positions = diff;
  }

  if (r.unmapped_positions > 0) {
    r.status = ColumnStatus::ContainsUnmapped;
  } else if (empty_map) {
    r.status = ColumnStatus::EmptyMap;
  } else {
    r.status = ColumnStatus::Consistent;
  }
  if (r.difference_positions > 0) {
    r.status = ColumnStatus::ColumnMismatch;
    r.error_code = "E_OUTPUT_DIFF";
    if (r.message.empty()) {
      r.message = "recoded output differs from the independent reference";
    }
    batch->reference_mismatch = true;
  }

  fs::path col_path = fs::path(out_dir) / "columns" /
                      (std::to_string(spec.column_index) + "_" +
                       sanitize_id(spec.id) + ".bin");
  std::string write_error;
  if (write_output_file(col_path.string(), output.data(), out_bytes,
                        &write_error) == 0) {
    r.status = ColumnStatus::ColumnMismatch;
    r.error_code = kColumnMismatch;
    r.message = write_error;
    structural_fail(kColumnMismatch, write_error);
  } else {
    r.output_path = col_path.string();
    ++batch->valid_columns;
  }

  batch->total_positions += spec.length;
  batch->total_unmapped += r.unmapped_positions;
  batch->total_differences += r.difference_positions;
  return r;
}

JsonValue column_json(const ColumnReport& r) {
  JsonValue::Object o;
  o["id"] = JsonValue(r.id);
  o["index"] = JsonValue(static_cast<long long>(r.column_index));
  o["length"] = JsonValue(static_cast<long long>(r.length));
  o["width"] = JsonValue(static_cast<long long>(r.width));
  o["out_width"] = JsonValue(static_cast<long long>(r.out_width));
  o["status"] = JsonValue(status_name(r.status));
  o["map_kind"] = JsonValue(map_kind_name(r.map_kind));
  if (!r.error_code.empty()) o["error_code"] = JsonValue(r.error_code);
  if (!r.message.empty()) o["message"] = JsonValue(r.message);
  if (!r.output_path.empty()) o["output"] = JsonValue(r.output_path);
  o["mapped_positions"] = JsonValue(static_cast<long long>(r.mapped_positions));
  o["unmapped_positions"] = JsonValue(static_cast<long long>(r.unmapped_positions));
  o["missing_code_total"] = JsonValue(static_cast<long long>(r.missing_code_total));
  o["difference_positions"] = JsonValue(static_cast<long long>(r.difference_positions));
  o["reference_present"] = JsonValue(r.reference_present);
  o["self_check_present"] = JsonValue(r.self_check_present);
  o["self_check_differences"] = JsonValue(static_cast<long long>(r.self_check_differences));
  o["unmapped_omitted"] = JsonValue(static_cast<long long>(r.unmapped_omitted));
  o["missing_codes_omitted"] = JsonValue(static_cast<long long>(r.missing_codes_omitted));
  o["difference_omitted"] = JsonValue(static_cast<long long>(r.difference_omitted));

  JsonValue::Array missing;
  for (uint32_t c : r.missing_codes_sample) missing.emplace_back(static_cast<long long>(c));
  o["missing_old_codes"] = JsonValue(std::move(missing));

  JsonValue::Array positions;
  for (const auto& p : r.unmapped_sample) {
    JsonValue::Object po;
    po["position"] = JsonValue(static_cast<long long>(p.position));
    po["original_code"] = JsonValue(static_cast<long long>(p.original_code));
    po["code"] = JsonValue(std::string(kCodeUnmapped));
    positions.emplace_back(std::move(po));
  }
  o["unmapped_positions_sample"] = JsonValue(std::move(positions));

  JsonValue::Array diffs;
  for (uint64_t p : r.difference_sample) diffs.emplace_back(static_cast<long long>(p));
  o["difference_positions_sample"] = JsonValue(std::move(diffs));

  JsonValue::Object timing;
  timing["calls"] = JsonValue(static_cast<long long>(r.calls));
  timing["median_ns"] = JsonValue(static_cast<long long>(r.time_median_ns));
  timing["p95_ns"] = JsonValue(static_cast<long long>(r.time_p95_ns));
  timing["p99_ns"] = JsonValue(static_cast<long long>(r.time_p99_ns));
  timing["max_ns"] = JsonValue(static_cast<long long>(r.time_max_ns));
  timing["rss_peak_bytes"] = JsonValue(static_cast<long long>(r.rss_peak_bytes));
  timing["rss_steady_baseline_bytes"] =
      JsonValue(static_cast<long long>(r.rss_steady_baseline_bytes));
  timing["rss_incremental_peak_bytes"] =
      JsonValue(static_cast<long long>(r.rss_incremental_peak_bytes));
  JsonValue::Array raw;
  for (uint64_t v : r.call_samples_ns) raw.emplace_back(static_cast<long long>(v));
  timing["samples_ns"] = JsonValue(std::move(raw));
  o["timing"] = JsonValue(std::move(timing));
  return JsonValue(std::move(o));
}

JsonValue timing_group_json(const GroupKey& key, const GroupAccum& g) {
  TimingSummary ts = summarize_ns(g.samples);
  JsonValue::Object o;
  o["length"] = JsonValue(static_cast<long long>(key.length));
  o["width"] = JsonValue(static_cast<long long>(key.width));
  o["out_width"] = JsonValue(static_cast<long long>(key.out_width));
  o["columns"] = JsonValue(static_cast<long long>(g.columns));
  o["calls"] = JsonValue(static_cast<long long>(ts.calls));
  o["median_ns"] = JsonValue(static_cast<long long>(ts.median_ns));
  o["p95_ns"] = JsonValue(static_cast<long long>(ts.p95_ns));
  o["p99_ns"] = JsonValue(static_cast<long long>(ts.p99_ns));
  o["max_ns"] = JsonValue(static_cast<long long>(ts.max_ns));
  o["p99_over_p95"] = JsonValue(ts.p99_over_p95);
  o["max_over_p95"] = JsonValue(ts.max_over_p95);
  o["median_ms"] = JsonValue(static_cast<double>(ts.median_ns) / 1e6);
  o["p95_ms"] = JsonValue(static_cast<double>(ts.p95_ns) / 1e6);
  o["p99_ms"] = JsonValue(static_cast<double>(ts.p99_ns) / 1e6);
  o["max_ms"] = JsonValue(static_cast<double>(ts.max_ns) / 1e6);
  o["output_bytes"] = JsonValue(static_cast<long long>(g.output_bytes));
  o["rss_peak_bytes"] = JsonValue(static_cast<long long>(g.rss_peak));
  o["rss_incremental_peak_bytes"] =
      JsonValue(static_cast<long long>(g.rss_incremental_peak));
  o["rss_ratio_absolute"] =
      JsonValue(g.output_bytes ? static_cast<double>(g.rss_peak) / g.output_bytes : 0.0);
  o["rss_ratio_incremental"] =
      JsonValue(g.output_bytes
                    ? static_cast<double>(g.rss_incremental_peak) / g.output_bytes
                    : 0.0);
  return JsonValue(std::move(o));
}

bool parse_u64_arg(const std::string& s, uint64_t* out) {
  if (s.empty()) return false;
  char* end = nullptr;
  errno = 0;
  unsigned long long v = std::strtoull(s.c_str(), &end, 10);
  if (errno != 0 || !end || *end != '\0') return false;
  *out = v;
  return true;
}

void usage(const char* argv0) {
  std::cerr
      << "usage: " << argv0 << " --input BATCH --output DIR [options]\n"
      << "  --iterations N       measured recode calls per column (default 9)\n"
      << "  --warmup N           warm-up calls before measurement (default 2)\n"
      << "  --diagnostic-cap N   batch-wide detail record cap (default 4096)\n"
      << "  --json PATH          summary path (default DIR/summary.json)\n"
      << "  --reference PATH     reference payload for a one-column batch\n"
      << "  --reference-dir DIR  per-column reference files named <id>.bin\n"
      << "  --no-reference       do not compare embedded reference files\n"
      << "  --self-check         independent sorted-map scan when no reference\n"
      << "  --quiet              suppress the text summary\n";
}

bool parse_args(int argc, char** argv, Options* opt, std::string* error) {
  std::vector<std::string> positional;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](std::string* out) -> bool {
      if (i + 1 >= argc) {
        *error = "missing value for " + a;
        return false;
      }
      *out = argv[++i];
      return true;
    };
    if (a == "--input" || a == "-i") {
      if (!need(&opt->input)) return false;
    } else if (a == "--output" || a == "-o") {
      if (!need(&opt->output_dir)) return false;
    } else if (a == "--json") {
      if (!need(&opt->json_path)) return false;
    } else if (a == "--iterations" || a == "--runs") {
      std::string v;
      if (!need(&v) || !parse_u64_arg(v, &opt->iterations)) {
        *error = "invalid --iterations";
        return false;
      }
    } else if (a == "--warmup") {
      std::string v;
      if (!need(&v) || !parse_u64_arg(v, &opt->warmup)) {
        *error = "invalid --warmup";
        return false;
      }
    } else if (a == "--diagnostic-cap") {
      std::string v;
      if (!need(&v) || !parse_u64_arg(v, &opt->diagnostic_cap)) {
        *error = "invalid --diagnostic-cap";
        return false;
      }
    } else if (a == "--reference") {
      if (!need(&opt->reference_path)) return false;
    } else if (a == "--reference-dir") {
      if (!need(&opt->reference_dir)) return false;
    } else if (a == "--no-reference") {
      opt->no_reference = true;
    } else if (a == "--self-check") {
      opt->self_check = true;
    } else if (a == "--quiet") {
      opt->quiet = true;
    } else if (a == "--help" || a == "-h") {
      usage(argv[0]);
      std::exit(0);
    } else if (!a.empty() && a[0] == '-') {
      *error = "unknown option " + a;
      return false;
    } else {
      positional.push_back(a);
    }
  }
  if (opt->input.empty() && !positional.empty()) opt->input = positional[0];
  if (positional.size() >= 2 && opt->output_dir == "out") opt->output_dir = positional[1];
  if (opt->input.empty()) {
    *error = "input batch is required";
    return false;
  }
  if (opt->json_path.empty()) opt->json_path = opt->output_dir + "/summary.json";
  if (opt->diagnostic_cap == 0) {
    *error = "--diagnostic-cap must be positive";
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  std::string arg_error;
  if (!parse_args(argc, argv, &opt, &arg_error)) {
    std::cerr << "fold_recode: " << arg_error << "\n";
    usage(argv[0]);
    return 4;
  }

  BatchReport batch;
  auto t0 = Clock::now();
  BatchSpec spec;
  std::string load_error;
  if (!load_batch(opt.input, &spec, &load_error)) {
    std::cerr << "[E_COLUMN_MISMATCH] whole-batch: " << load_error << "\n";
    return 2;
  }
  if (spec.columns.empty()) {
    std::cerr << "[E_COLUMN_MISMATCH] whole-batch: batch contains zero columns\n";
    return 2;
  }

  if (!opt.reference_path.empty() && spec.columns.size() == 1) {
    spec.columns[0].reference_path = opt.reference_path;
    spec.columns[0].reference_bytes = spec.columns[0].output_bytes();
  }
  if (!opt.reference_dir.empty()) {
    for (auto& c : spec.columns) {
      fs::path p = fs::path(opt.reference_dir) /
                   (sanitize_id(c.id) + ".bin");
      if (file_exists(p.string())) {
        c.reference_path = p.string();
        c.reference_bytes = c.output_bytes();
      }
    }
  }

  std::error_code ec;
  fs::create_directories(opt.output_dir, ec);
  if (ec) {
    std::cerr << "[E_COLUMN_MISMATCH] whole-batch: cannot create output dir "
              << opt.output_dir << ": " << ec.message() << "\n";
    return 2;
  }
  fs::create_directories(fs::path(opt.output_dir) / "columns", ec);
  if (ec) {
    std::cerr << "[E_COLUMN_MISMATCH] whole-batch: cannot create output columns dir: "
              << ec.message() << "\n";
    return 2;
  }

  auto load_end = Clock::now();
  batch.load_ms = std::chrono::duration<double, std::milli>(load_end - t0).count();
  reclaim_allocator_memory();

  DiagnosticBudget budget;
  budget.limit = opt.diagnostic_cap;
  auto process_start = Clock::now();
  batch.columns.reserve(spec.columns.size());
  for (const auto& c : spec.columns) {
    ColumnReport r = process_column(c, opt, opt.output_dir, &budget, &batch);
    GroupKey key{c.width, c.effective_out_width(), c.length};
    auto& g = batch.groups[key];
    g.output_bytes = c.output_bytes();
    g.columns += 1;
    g.rss_peak = std::max(g.rss_peak, r.rss_peak_bytes);
    g.rss_incremental_peak =
        std::max(g.rss_incremental_peak, r.rss_incremental_peak_bytes);
    g.samples.insert(g.samples.end(), r.call_samples_ns.begin(),
                     r.call_samples_ns.end());
    batch.columns.push_back(std::move(r));
    reclaim_allocator_memory();
  }
  auto process_end = Clock::now();
  batch.process_ms =
      std::chrono::duration<double, std::milli>(process_end - process_start).count();
  batch.total_ms = batch.load_ms + batch.process_ms;
  batch.peak_rss = process_peak_rss_bytes();

  JsonValue::Object root;
  root["program"] = JsonValue(std::string("fold_recode"));
  root["format_version"] = JsonValue(1LL);
  root["input"] = JsonValue(opt.input);
  root["output_dir"] = JsonValue(opt.output_dir);
  root["diagnostic_cap"] = JsonValue(static_cast<long long>(budget.limit));
  root["diagnostic_records"] = JsonValue(static_cast<long long>(budget.used));
  uint64_t omitted = 0;
  for (const auto& c : batch.columns) {
    omitted += c.unmapped_omitted + c.missing_codes_omitted + c.difference_omitted;
  }
  root["diagnostic_omitted"] = JsonValue(static_cast<long long>(omitted));
  root["total_positions"] = JsonValue(static_cast<long long>(batch.total_positions));
  root["total_unmapped_positions"] =
      JsonValue(static_cast<long long>(batch.total_unmapped));
  root["total_difference_positions"] =
      JsonValue(static_cast<long long>(batch.total_differences));
  root["valid_columns"] = JsonValue(static_cast<long long>(batch.valid_columns));
  root["invalid_columns"] = JsonValue(static_cast<long long>(batch.invalid_columns));

  JsonValue::Array cols;
  for (const auto& c : batch.columns) cols.push_back(column_json(c));
  root["columns"] = JsonValue(std::move(cols));

  JsonValue::Array timing;
  for (const auto& kv : batch.groups) timing.push_back(timing_group_json(kv.first, kv.second));
  root["timing"] = JsonValue(std::move(timing));

  JsonValue::Object b;
  b["load_ms"] = JsonValue(batch.load_ms);
  b["process_ms"] = JsonValue(batch.process_ms);
  b["total_ms"] = JsonValue(batch.total_ms);
  b["peak_rss_bytes"] = JsonValue(static_cast<long long>(batch.peak_rss));
  b["peak_rss_mib"] =
      JsonValue(static_cast<double>(batch.peak_rss) / (1024.0 * 1024.0));
  bool tier_a = batch.peak_rss <= 96ull * 1024 * 1024 && batch.total_ms <= 4000.0;
  bool tier_b = batch.peak_rss <= 128ull * 1024 * 1024 && batch.total_ms <= 2400.0;
  b["tier_a"] = JsonValue(tier_a);
  b["tier_b"] = JsonValue(tier_b);
  b["resource_tier"] = JsonValue(std::string(tier_a ? "A" : (tier_b ? "B" : "FAIL")));
  b["structural_error"] = JsonValue(batch.structural_error);
  b["reference_mismatch"] = JsonValue(batch.reference_mismatch);
  root["batch"] = JsonValue(std::move(b));

  int exit_code = 0;
  if (batch.structural_error) exit_code = 2;
  else if (batch.reference_mismatch) exit_code = 3;
  root["exit_code"] = JsonValue(static_cast<long long>(exit_code));
  root["status"] = JsonValue(std::string(exit_code == 0 ? "PASS" : "FAIL"));

  JsonValue::Array errors;
  for (const auto& c : batch.columns) {
    if (!c.error_code.empty()) {
      JsonValue::Object e;
      e["code"] = JsonValue(c.error_code);
      e["column_id"] = JsonValue(c.id);
      e["column_index"] = JsonValue(static_cast<long long>(c.column_index));
      e["message"] = JsonValue(c.message);
      errors.emplace_back(std::move(e));
    }
  }
  root["errors"] = JsonValue(std::move(errors));

  std::ofstream jf(opt.json_path, std::ios::binary | std::ios::trunc);
  if (!jf) {
    std::cerr << "[E_COLUMN_MISMATCH] whole-batch: cannot write "
              << opt.json_path << "\n";
    return 2;
  }
  jf << JsonValue(std::move(root)).dump(2) << "\n";

  if (!opt.quiet) {
    std::cout << "fold_recode: " << batch.valid_columns << " valid / "
              << batch.invalid_columns << " invalid columns, "
              << batch.total_positions << " positions, "
              << batch.total_differences << " differences, "
              << batch.total_unmapped << " unmapped\n";
    std::cout << "batch: " << human_ms(batch.total_ms) << ", peak RSS "
              << human_bytes(batch.peak_rss) << ", tier "
              << (tier_a ? "A" : (tier_b ? "B" : "FAIL")) << "\n";
    for (const auto& kv : batch.groups) {
      TimingSummary gs = summarize_ns(kv.second.samples);
      std::cout << "  width=" << kv.first.width << " length=" << kv.first.length
                << " calls=" << gs.calls << " median=" << human_ms(gs.median_ns / 1e6)
                << " p95=" << human_ms(gs.p95_ns / 1e6)
                << " p99=" << human_ms(gs.p99_ns / 1e6)
                << " max=" << human_ms(gs.max_ns / 1e6)
                << " rss=" << human_bytes(kv.second.rss_peak) << "\n";
    }
  }
  return exit_code;
}
