#include "mycology/pipeline.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <limits>
#include <memory>
#include <queue>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace mycology {
namespace {

constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
constexpr std::uint64_t kFnvPrime = 1099511628211ull;

std::uint64_t hash_bytes(std::uint64_t hash, const void* data, std::size_t size) noexcept {
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  for (std::size_t i = 0; i < size; ++i) {
    hash ^= bytes[i];
    hash *= kFnvPrime;
  }
  return hash;
}

template <typename T>
std::uint64_t hash_integer(std::uint64_t hash, T value) noexcept {
  std::array<std::uint8_t, sizeof(T)> bytes{};
  using U = typename std::make_unsigned<T>::type;
  const U converted = static_cast<U>(value);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<std::uint8_t>(converted >> (8 * i));
  }
  return hash_bytes(hash, bytes.data(), bytes.size());
}

std::uint64_t hash_string(std::uint64_t hash, std::string_view value) noexcept {
  hash = hash_integer(hash, static_cast<std::uint64_t>(value.size()));
  return hash_bytes(hash, value.data(), value.size());
}

void append_u64(std::string& out, std::uint64_t value) {
  char buffer[32];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  out.append(buffer, result.ptr);
}

void append_double(std::string& out, double value) {
  char buffer[64];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                    std::chars_format::fixed, 9);
  out.append(buffer, result.ptr);
}

void append_json_string(std::string& out, std::string_view value) {
  out.push_back('"');
  static constexpr char hex[] = "0123456789abcdef";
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
        if (c < 0x20) {
          out += "\\u00";
          out.push_back(hex[c >> 4]);
          out.push_back(hex[c & 0x0f]);
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
}

std::string json_escape(std::string_view value) {
  std::string result;
  result.reserve(value.size() + 2);
  append_json_string(result, value);
  return result;
}

std::string tsv_escape(std::string_view value) {
  std::string result;
  result.reserve(value.size());
  for (const char c : value) {
    switch (c) {
      case '\\':
        result += "\\\\";
        break;
      case '\t':
        result += "\\t";
        break;
      case '\n':
        result += "\\n";
        break;
      case '\r':
        result += "\\r";
        break;
      default:
        result.push_back(c);
        break;
    }
  }
  return result;
}

class BufferedWriter {
 public:
  BufferedWriter() = default;
  explicit BufferedWriter(const std::string& path) { open(path); }
  ~BufferedWriter() { close_noexcept(); }

  BufferedWriter(const BufferedWriter&) = delete;
  BufferedWriter& operator=(const BufferedWriter&) = delete;

  void open(const std::string& path) {
    path_ = path;
    file_ = std::fopen(path.c_str(), "wb");
    if (file_ == nullptr) {
      throw std::runtime_error("cannot open output file '" + path + "': " +
                               std::strerror(errno));
    }
    buffer_.reserve(1u << 20);
  }

  void write(std::string_view bytes) {
    if (bytes.empty()) {
      return;
    }
    if (buffer_.size() + bytes.size() > (1u << 20)) {
      flush();
      if (bytes.size() > (1u << 20)) {
        write_direct(bytes);
        return;
      }
    }
    buffer_.append(bytes.data(), bytes.size());
  }

  void flush() {
    if (!buffer_.empty()) {
      write_direct(buffer_);
      buffer_.clear();
    }
  }

  void close() {
    if (file_ == nullptr) {
      return;
    }
    flush();
    const bool flush_ok = std::fflush(file_) == 0;
    const bool close_ok = std::fclose(file_) == 0;
    file_ = nullptr;
    if (!flush_ok || !close_ok) {
      throw std::runtime_error("failed to close output file '" + path_ + "': " +
                               std::strerror(errno));
    }
  }

  bool is_open() const noexcept { return file_ != nullptr; }

  void close_noexcept() noexcept {
    if (file_ == nullptr) {
      return;
    }
    try {
      flush();
    } catch (...) {
    }
    std::fclose(file_);
    file_ = nullptr;
  }

 private:
  void write_direct(std::string_view bytes) {
    const char* data = bytes.data();
    std::size_t remaining = bytes.size();
    while (remaining != 0) {
      const std::size_t written = std::fwrite(data, 1, remaining, file_);
      if (written == 0) {
        throw std::runtime_error("failed to write output file '" + path_ + "': " +
                                 std::strerror(errno));
      }
      data += written;
      remaining -= written;
    }
  }

  std::string path_;
  FILE* file_ = nullptr;
  std::string buffer_;
};

class InternPool {
 public:
  std::uint32_t intern(std::string_view value) {
    const std::string key(value);
    const auto found = index_.find(key);
    if (found != index_.end()) {
      return found->second;
    }
    const std::uint32_t id = static_cast<std::uint32_t>(values_.size());
    values_.push_back(key);
    index_.emplace(values_.back(), id);
    return id;
  }

  const std::string& get(std::uint32_t id) const { return values_.at(id); }
  std::size_t size() const noexcept { return values_.size(); }

 private:
  std::vector<std::string> values_;
  std::unordered_map<std::string, std::uint32_t> index_;
};

struct RecheckEntry {
  std::uint32_t shed = 0;
  std::uint32_t batch = 0;
  std::uint32_t image = 0;
  std::uint32_t region = 0;
  std::uint32_t threshold_ppm = 0;
  std::uint32_t anomaly_ppm = 0;
  std::uint64_t effective_pixels = 0;
  double anomaly = 0.0;
  Metric metric = Metric::Entropy;
  Decision decision = Decision::Clear;
};

struct InvalidEntry {
  std::uint32_t shed = 0;
  std::uint32_t batch = 0;
  std::uint32_t image = 0;
  std::uint32_t region = 0;
  InvalidReason reason = InvalidReason::None;
  std::uint64_t sequence = 0;
};

class FixedInvalidCollector {
 public:
  FixedInvalidCollector(std::size_t limit, const InternPool& images)
      : limit_(limit), images_(&images) {
    heap_.reserve(limit);
  }

  void add(const InvalidEntry& entry) {
    ++total_;
    const Less less{images_};
    if (heap_.size() < limit_) {
      heap_.push_back(entry);
      std::push_heap(heap_.begin(), heap_.end(), less);
      return;
    }
    if (limit_ == 0 || !less(entry, heap_.front())) {
      return;
    }
    std::pop_heap(heap_.begin(), heap_.end(), less);
    heap_.back() = entry;
    std::push_heap(heap_.begin(), heap_.end(), less);
  }

  std::vector<InvalidEntry> sorted() const {
    std::vector<InvalidEntry> result = heap_;
    std::sort(result.begin(), result.end(), Less{images_});
    return result;
  }

  std::uint64_t total() const noexcept { return total_; }
  std::size_t retained() const noexcept { return heap_.size(); }
  std::uint64_t truncated() const noexcept {
    return total_ > heap_.size() ? total_ - heap_.size() : 0;
  }

 private:
  // The report order is image id, partition id, then reason. Using this order
  // with std::*_heap gives a max-heap; retaining only entries smaller than the
  // root keeps the globally first 64 details without storing every invalid
  // record in a pathological batch.
  struct Less {
    const InternPool* images = nullptr;
    bool operator()(const InvalidEntry& a, const InvalidEntry& b) const {
      const std::string& aimage = images->get(a.image);
      const std::string& bimage = images->get(b.image);
      if (aimage != bimage) return aimage < bimage;
      if (a.region != b.region) return a.region < b.region;
      if (a.reason != b.reason) return a.reason < b.reason;
      if (a.shed != b.shed) return a.shed < b.shed;
      if (a.batch != b.batch) return a.batch < b.batch;
      return a.sequence < b.sequence;
    }
  };

  std::size_t limit_;
  const InternPool* images_;
  std::uint64_t total_ = 0;
  std::vector<InvalidEntry> heap_;
};

class ResultWriter {
 public:
  ResultWriter(const AnalyzeOptions& options, BatchSummary& summary)
      : options_(options), summary_(summary) {
    std::filesystem::create_directories(options_.output_dir);
    if (options_.write_distributions_jsonl) {
      regions_.open(path("regions.jsonl"));
    }
    summary_.distribution_hash = kFnvOffset;
    summary_.invalid_hash = kFnvOffset;
    invalid_.reset(new FixedInvalidCollector(kFixedInvalidDetailLimit, images_));
  }

  void on_region(const RegionResultView& region) {
    const std::uint32_t shed = sheds_.intern(region.shed_id);
    const std::uint32_t batch = batches_.intern(region.batch_id);
    const std::uint32_t image = images_.intern(region.image_id);
    (void)shed;
    (void)batch;
    (void)image;

    ++summary_.distribution_records;
    update_distribution_hash(region);

    if (region.judgeable) {
      ++summary_.partitions_judgeable;
      if (region.decision == Decision::Recheck) {
        ++summary_.recheck_true;
      } else {
        ++summary_.recheck_false;
      }
      RecheckEntry entry;
      entry.shed = shed;
      entry.batch = batch;
      entry.image = image;
      entry.region = region.region;
      entry.threshold_ppm = region.policy.threshold_ppm;
      entry.anomaly_ppm = region.anomaly.ppm;
      entry.effective_pixels = region.effective_pixels;
      entry.anomaly = region.anomaly.value;
      entry.metric = region.policy.metric;
      entry.decision = region.decision;
      recheck_.push_back(entry);
    }

    if (options_.write_distributions_jsonl) {
      write_region_json(region, shed, batch, image);
    }
  }

  void on_invalid(const InvalidRecordView& invalid) {
    ++summary_.invalid_records_total;
    switch (invalid.reason) {
      case InvalidReason::InsufficientSamples:
        ++summary_.partitions_insufficient;
        break;
      case InvalidReason::RegionOutOfRange:
        ++summary_.partitions_out_of_range;
        break;
      case InvalidReason::None:
        break;
      default:
        ++summary_.image_level_invalid_records;
        break;
    }

    InvalidEntry entry;
    entry.shed = sheds_.intern(invalid.shed_id);
    entry.batch = batches_.intern(invalid.batch_id);
    entry.image = images_.intern(invalid.image_id);
    entry.region = invalid.region;
    entry.reason = invalid.reason;
    entry.sequence = invalid.sequence;
    invalid_->add(entry);

    summary_.invalid_hash = hash_integer(summary_.invalid_hash, invalid.sequence);
    summary_.invalid_hash = hash_string(summary_.invalid_hash, invalid.shed_id);
    summary_.invalid_hash = hash_string(summary_.invalid_hash, invalid.batch_id);
    summary_.invalid_hash = hash_string(summary_.invalid_hash, invalid.image_id);
    summary_.invalid_hash = hash_integer(summary_.invalid_hash, invalid.region);
    summary_.invalid_hash =
        hash_integer(summary_.invalid_hash, static_cast<std::uint32_t>(invalid.reason));
  }

  void on_image(const ImageAnalysisSummary& image) {
    ++summary_.image_records;
    if (image.image_judgeable) {
      ++summary_.image_records_judgeable;
    } else {
      ++summary_.image_records_unjudgeable;
    }
    summary_.partitions_present += image.regions_present;
    summary_.effective_pixels += image.effective_pixels;
  }

  void finalize() {
    summary_.partitions_unjudgeable =
        summary_.partitions_insufficient + summary_.partitions_out_of_range;
    summary_.partition_records_total =
        summary_.partitions_judgeable + summary_.partitions_unjudgeable;

    if (regions_.is_open()) {
      regions_.close();
    }
    write_recheck(false);
    write_recheck(true);
    write_invalid();
    summary_.invalid_details_written = invalid_->retained();
    summary_.invalid_details_truncated = invalid_->truncated();
  }

 private:
  std::string path(const std::string& name) const {
    return (std::filesystem::path(options_.output_dir) / name).string();
  }

  void update_distribution_hash(const RegionResultView& region) {
    std::uint64_t hash = summary_.distribution_hash;
    hash = hash_string(hash, region.shed_id);
    hash = hash_string(hash, region.batch_id);
    hash = hash_string(hash, region.image_id);
    hash = hash_integer(hash, region.sequence);
    hash = hash_integer(hash, region.width);
    hash = hash_integer(hash, region.height);
    hash = hash_integer(hash, region.region);
    hash = hash_integer(hash, region.effective_pixels);
    hash = hash_integer(hash, region.policy.region_count);
    hash = hash_integer(hash, region.policy.min_samples);
    hash = hash_integer(hash, region.policy.threshold_ppm);
    hash = hash_integer(hash, static_cast<std::uint32_t>(region.policy.metric));
    hash = hash_integer(hash, region.judgeable ? 1u : 0u);
    hash = hash_integer(hash, static_cast<std::uint32_t>(region.decision));
    hash = hash_integer(hash, static_cast<std::uint32_t>(region.reason));
    for (const std::uint64_t count : region.histogram->counts) {
      hash = hash_integer(hash, count);
    }
    summary_.distribution_hash = hash;
  }

  void write_region_json(const RegionResultView& region, std::uint32_t,
                         std::uint32_t, std::uint32_t) {
    line_.clear();
    line_.reserve(2304);
    line_ += "{\"type\":\"region\",\"shed\":";
    append_json_string(line_, region.shed_id);
    line_ += ",\"batch\":";
    append_json_string(line_, region.batch_id);
    line_ += ",\"image\":";
    append_json_string(line_, region.image_id);
    line_ += ",\"sequence\":";
    append_u64(line_, region.sequence);
    line_ += ",\"width\":";
    append_u64(line_, region.width);
    line_ += ",\"height\":";
    append_u64(line_, region.height);
    line_ += ",\"region\":";
    append_u64(line_, region.region);
    line_ += ",\"effective_pixels\":";
    append_u64(line_, region.effective_pixels);
    line_ += ",\"region_count\":";
    append_u64(line_, region.policy.region_count);
    line_ += ",\"min_samples\":";
    append_u64(line_, region.policy.min_samples);
    line_ += ",\"metric\":\"";
    line_ += metric_name(region.policy.metric);
    line_ += "\",\"threshold_ppm\":";
    append_u64(line_, region.policy.threshold_ppm);
    line_ += ",\"anomaly\":";
    append_double(line_, region.anomaly.value);
    line_ += ",\"anomaly_ppm\":";
    append_u64(line_, region.anomaly.ppm);
    line_ += ",\"judgeable\":";
    line_ += region.judgeable ? "true" : "false";
    line_ += ",\"decision\":\"";
    line_ += region.decision == Decision::Recheck
                 ? "recheck"
                 : (region.decision == Decision::Clear ? "clear" : "unjudgeable");
    line_ += "\",\"reason\":\"";
    line_ += invalid_reason_name(region.reason);
    line_ += "\",\"counts\":[";
    for (std::size_t i = 0; i < kGrayLevels; ++i) {
      if (i != 0) {
        line_.push_back(',');
      }
      append_u64(line_, region.histogram->counts[i]);
    }
    line_ += "]}\n";
    regions_.write(line_);
  }

  void sort_recheck(bool grouped) {
    if (grouped) {
      std::sort(recheck_.begin(), recheck_.end(),
                [this](const RecheckEntry& a, const RecheckEntry& b) {
                  if (a.shed != b.shed) return sheds_.get(a.shed) < sheds_.get(b.shed);
                  if (a.batch != b.batch) return batches_.get(a.batch) < batches_.get(b.batch);
                  if (a.anomaly != b.anomaly) return a.anomaly > b.anomaly;
                  if (a.anomaly_ppm != b.anomaly_ppm) return a.anomaly_ppm > b.anomaly_ppm;
                  if (a.image != b.image) return images_.get(a.image) < images_.get(b.image);
                  return a.region < b.region;
                });
    } else {
      std::sort(recheck_.begin(), recheck_.end(),
                [this](const RecheckEntry& a, const RecheckEntry& b) {
                  if (a.shed != b.shed) return sheds_.get(a.shed) < sheds_.get(b.shed);
                  if (a.anomaly != b.anomaly) return a.anomaly > b.anomaly;
                  if (a.anomaly_ppm != b.anomaly_ppm) return a.anomaly_ppm > b.anomaly_ppm;
                  if (a.batch != b.batch) return batches_.get(a.batch) < batches_.get(b.batch);
                  if (a.image != b.image) return images_.get(a.image) < images_.get(b.image);
                  return a.region < b.region;
                });
    }
  }

  std::uint64_t hash_recheck() {
    std::uint64_t hash = kFnvOffset;
    for (const RecheckEntry& entry : recheck_) {
      hash = hash_string(hash, sheds_.get(entry.shed));
      hash = hash_string(hash, batches_.get(entry.batch));
      hash = hash_string(hash, images_.get(entry.image));
      hash = hash_integer(hash, entry.region);
      hash = hash_integer(hash, entry.anomaly_ppm);
      hash = hash_integer(hash, static_cast<std::uint32_t>(entry.decision));
      hash = hash_integer(hash, entry.threshold_ppm);
      hash = hash_integer(hash, static_cast<std::uint32_t>(entry.metric));
      hash = hash_integer(hash, entry.effective_pixels);
    }
    return hash;
  }

  void write_recheck(bool daily_only) {
    sort_recheck(false);
    summary_.recheck_hash = hash_recheck();
    BufferedWriter out(path(daily_only ? "daily_recheck.tsv" : "recheck.tsv"));
    std::string line;
    line.reserve(512);
    line += "rank\tshed_id\tbatch_id\timage_id\tregion\tanomaly\tanomaly_ppm"
            "\tdecision\tmetric\tthreshold_ppm\teffective_pixels\n";
    out.write(line);

    std::uint64_t rank = 0;
    std::string previous_shed;
    bool first = true;
    for (const RecheckEntry& entry : recheck_) {
      if (daily_only && entry.decision != Decision::Recheck) {
        continue;
      }
      const std::string& shed = sheds_.get(entry.shed);
      if (first || shed != previous_shed) {
        rank = 0;
        previous_shed = shed;
        first = false;
      }
      ++rank;
      line.clear();
      append_u64(line, rank);
      line.push_back('\t');
      line += tsv_escape(shed);
      line.push_back('\t');
      line += tsv_escape(batches_.get(entry.batch));
      line.push_back('\t');
      line += tsv_escape(images_.get(entry.image));
      line.push_back('\t');
      append_u64(line, entry.region);
      line.push_back('\t');
      append_double(line, entry.anomaly);
      line.push_back('\t');
      append_u64(line, entry.anomaly_ppm);
      line.push_back('\t');
      line += entry.decision == Decision::Recheck ? "recheck" : "clear";
      line.push_back('\t');
      line += metric_name(entry.metric);
      line.push_back('\t');
      append_u64(line, entry.threshold_ppm);
      line.push_back('\t');
      append_u64(line, entry.effective_pixels);
      line.push_back('\n');
      out.write(line);
    }
    out.close();

    if (daily_only) {
      return;
    }

    // The grouped audit view is identical in content but keeps each batch
    // contiguous. The canonical recheck.tsv remains globally ordered inside a
    // shed so adjacent-score inversion checks do not depend on batch grouping.
    sort_recheck(true);
    BufferedWriter grouped(path("recheck_grouped.tsv"));
    line = "shed_id\tbatch_id\timage_id\tregion\tanomaly\tanomaly_ppm\tdecision"
           "\tmetric\tthreshold_ppm\teffective_pixels\n";
    grouped.write(line);
    for (const RecheckEntry& entry : recheck_) {
      line.clear();
      line += tsv_escape(sheds_.get(entry.shed));
      line.push_back('\t');
      line += tsv_escape(batches_.get(entry.batch));
      line.push_back('\t');
      line += tsv_escape(images_.get(entry.image));
      line.push_back('\t');
      append_u64(line, entry.region);
      line.push_back('\t');
      append_double(line, entry.anomaly);
      line.push_back('\t');
      append_u64(line, entry.anomaly_ppm);
      line.push_back('\t');
      line += entry.decision == Decision::Recheck ? "recheck" : "clear";
      line.push_back('\t');
      line += metric_name(entry.metric);
      line.push_back('\t');
      append_u64(line, entry.threshold_ppm);
      line.push_back('\t');
      append_u64(line, entry.effective_pixels);
      line.push_back('\n');
      grouped.write(line);
    }
    grouped.close();
  }

  void write_invalid() {
    BufferedWriter out(path("unjudgeable.tsv"));
    std::string line = "shed_id\tbatch_id\timage_id\tregion\treason\n";
    out.write(line);
    const std::vector<InvalidEntry> details = invalid_->sorted();
    for (const InvalidEntry& entry : details) {
      line.clear();
      line += tsv_escape(sheds_.get(entry.shed));
      line.push_back('\t');
      line += tsv_escape(batches_.get(entry.batch));
      line.push_back('\t');
      line += tsv_escape(images_.get(entry.image));
      line.push_back('\t');
      append_u64(line, entry.region);
      line.push_back('\t');
      line += invalid_reason_name(entry.reason);
      line.push_back('\n');
      out.write(line);
    }
    line = "# truncated\t";
    append_u64(line, invalid_->truncated());
    line += "\n";
    out.write(line);
    out.close();
  }

  AnalyzeOptions options_;
  BatchSummary& summary_;
  InternPool sheds_;
  InternPool batches_;
  InternPool images_;
  BufferedWriter regions_;
  std::vector<RecheckEntry> recheck_;
  std::unique_ptr<FixedInvalidCollector> invalid_;
  std::string line_;
};

}  // namespace

std::uint64_t process_rss_kib() noexcept {
  std::ifstream status("/proc/self/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.rfind("VmRSS:", 0) == 0) {
      const char* p = line.c_str() + 6;
      while (*p == ' ' || *p == '\t') ++p;
      char* end = nullptr;
      const unsigned long value = std::strtoul(p, &end, 10);
      if (end != p) return value;
    }
  }
  return 0;
}

std::uint64_t peak_rss_kib() noexcept {
  std::ifstream status("/proc/self/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.rfind("VmHWM:", 0) == 0) {
      const char* p = line.c_str() + 6;
      while (*p == ' ' || *p == '\t') ++p;
      char* end = nullptr;
      const unsigned long value = std::strtoul(p, &end, 10);
      if (end != p) return value;
    }
  }
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    return static_cast<std::uint64_t>(usage.ru_maxrss);
  }
  return 0;
}

namespace {

void write_summary(const BatchSummary& summary) {
  if (summary.output_dir.empty()) {
    return;
  }
  std::filesystem::create_directories(summary.output_dir);
  const std::filesystem::path target =
      std::filesystem::path(summary.output_dir) / "summary.json";
  const std::filesystem::path temporary = target.string() + ".tmp";
  std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("cannot write " + temporary.string());
  }

  auto hex = [](std::uint64_t value) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result = "0x";
    for (int shift = 60; shift >= 0; shift -= 4) {
      result.push_back(digits[(value >> shift) & 0x0f]);
    }
    return result;
  };
  auto field_string = [&](const char* name, std::string_view value, bool comma = true) {
    out << "  \"" << name << "\": " << json_escape(value) << (comma ? ",\n" : "\n");
  };
  auto field_u64 = [&](const char* name, std::uint64_t value, bool comma = true) {
    out << "  \"" << name << "\": " << value << (comma ? ",\n" : "\n");
  };

  out << "{\n";
  field_string("schema", "mycology-batch-summary/1");
  field_string("status", summary.ok ? "ok" : "error");
  field_string("error", summary.error);
  field_string("input", summary.input);
  field_string("output_dir", summary.output_dir);
  field_u64("input_bytes", summary.input_bytes);
  field_u64("image_records", summary.image_records);
  field_u64("image_records_judgeable", summary.image_records_judgeable);
  field_u64("image_records_unjudgeable", summary.image_records_unjudgeable);
  field_u64("partitions_present", summary.partitions_present);
  field_u64("partitions_judgeable", summary.partitions_judgeable);
  field_u64("partitions_insufficient", summary.partitions_insufficient);
  field_u64("partitions_out_of_range", summary.partitions_out_of_range);
  field_u64("partitions_unjudgeable", summary.partitions_unjudgeable);
  field_u64("partition_records_total", summary.partition_records_total);
  field_u64("recheck_true", summary.recheck_true);
  field_u64("recheck_false", summary.recheck_false);
  field_u64("invalid_records_total", summary.invalid_records_total);
  field_u64("image_level_invalid_records", summary.image_level_invalid_records);
  field_u64("invalid_details_written", summary.invalid_details_written);
  field_u64("invalid_details_truncated", summary.invalid_details_truncated);
  field_u64("invalid_detail_limit", BatchSummary::invalid_detail_limit);
  field_u64("effective_pixels", summary.effective_pixels);
  field_u64("distribution_records", summary.distribution_records);
  field_u64("distribution_hash", summary.distribution_hash);
  field_u64("recheck_hash", summary.recheck_hash);
  field_u64("invalid_hash", summary.invalid_hash);
  out << "  \"distribution_hash_hex\": " << json_escape(hex(summary.distribution_hash))
      << ",\n";
  out << "  \"recheck_hash_hex\": " << json_escape(hex(summary.recheck_hash)) << ",\n";
  out << "  \"invalid_hash_hex\": " << json_escape(hex(summary.invalid_hash)) << ",\n";
  out << "  \"elapsed_ms\": ";
  out << std::fixed << std::setprecision(3) << summary.elapsed_ms << ",\n";
  field_u64("peak_rss_kib", summary.peak_rss_kib);
  field_u64("peak_rss_mib", (summary.peak_rss_kib + 1023) / 1024);
  field_u64("current_rss_kib", summary.current_rss_kib);
  field_u64("chunk_bytes", summary.chunk_bytes);
  field_string("decision_rule", "anomaly_ppm >= threshold_ppm", true);
  std::string outputs;
  for (const char* name : {"regions.jsonl", "recheck.tsv", "recheck_grouped.tsv",
                           "daily_recheck.tsv", "unjudgeable.tsv"}) {
    const auto candidate = std::filesystem::path(summary.output_dir) / name;
    std::error_code exists_error;
    if (!std::filesystem::exists(candidate, exists_error) || exists_error) {
      continue;
    }
    if (!outputs.empty()) {
      outputs.push_back(',');
    }
    outputs += name;
  }
  field_string("outputs", outputs, false);
  out << "}\n";
  out.close();
  if (!out) {
    throw std::runtime_error("failed to close " + temporary.string());
  }
  std::error_code ec;
  std::filesystem::rename(temporary, target, ec);
  if (ec) {
    std::filesystem::remove(target, ec);
    ec.clear();
    std::filesystem::rename(temporary, target, ec);
    if (ec) {
      throw std::runtime_error("cannot replace " + target.string() + ": " + ec.message());
    }
  }
}

BatchSummary run_batch(const std::string& label, std::uint64_t input_bytes,
                       const AnalyzeOptions& options,
                       const std::function<void(BatchStreamDecoder&)>& feeder) {
  BatchSummary summary;
  summary.input = label;
  summary.output_dir = options.output_dir;
  summary.input_bytes = input_bytes;
  summary.chunk_bytes = options.chunk_bytes;
  const auto started = std::chrono::steady_clock::now();

  try {
    if (summary.output_dir.empty()) {
      throw std::invalid_argument("output directory must not be empty");
    }
    std::filesystem::create_directories(summary.output_dir);

    ResultWriter writer(options, summary);

    BatchStreamDecoder decoder;
    std::unique_ptr<ImageAnalyzer> analyzer(new ImageAnalyzer());
    decoder.set_callbacks(StreamCallbacks{
        [&](const ImageInput& image) {
          const ImageAnalysisSummary image_summary = analyzer->analyze(
              image,
              [&](const RegionResultView& region) { writer.on_region(region); },
              [&](const InvalidRecordView& invalid) { writer.on_invalid(invalid); });
          writer.on_image(image_summary);
        }});
    feeder(decoder);
    decoder.finish();
    writer.finalize();
    summary.ok = true;
  } catch (const std::exception& error) {
    summary.ok = false;
    summary.error = error.what();
  }

  const auto finished = std::chrono::steady_clock::now();
  summary.elapsed_ms =
      std::chrono::duration<double, std::milli>(finished - started).count();
  summary.peak_rss_kib = peak_rss_kib();
  summary.current_rss_kib = process_rss_kib();

  try {
    write_summary(summary);
  } catch (const std::exception& error) {
    summary.ok = false;
    if (summary.error.empty()) {
      summary.error = error.what();
    }
  }

#if defined(__GLIBC__)
  if (options.trim_allocator_after_batch) {
    malloc_trim(0);
  }
#endif
  return summary;
}

}  // namespace

struct BatchProcessor::Impl {};

BatchProcessor::BatchProcessor() : impl_(new Impl()) {}
BatchProcessor::~BatchProcessor() { delete impl_; }

BatchSummary BatchProcessor::process_file(const std::string& input_path,
                                          const AnalyzeOptions& options) {
  AnalyzeOptions effective = options;
  if (effective.input_label.empty()) {
    effective.input_label = input_path;
  }

  const int fd = ::open(input_path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    BatchSummary summary;
    summary.ok = false;
    summary.error = "cannot open input '" + input_path + "': " + std::strerror(errno);
    summary.input = effective.input_label;
    summary.output_dir = effective.output_dir;
    summary.chunk_bytes = effective.chunk_bytes;
    summary.peak_rss_kib = peak_rss_kib();
    summary.current_rss_kib = process_rss_kib();
    try {
      write_summary(summary);
    } catch (...) {
    }
    return summary;
  }

  struct stat stat_buffer {};
  if (::fstat(fd, &stat_buffer) != 0 || stat_buffer.st_size < 0) {
    const std::string message = "cannot stat input '" + input_path + "': " +
                                std::strerror(errno);
    ::close(fd);
    BatchSummary summary;
    summary.ok = false;
    summary.error = message;
    summary.input = effective.input_label;
    summary.output_dir = effective.output_dir;
    summary.chunk_bytes = effective.chunk_bytes;
    try {
      write_summary(summary);
    } catch (...) {
    }
    return summary;
  }

  const std::size_t file_size = static_cast<std::size_t>(stat_buffer.st_size);
  const std::size_t chunk_size =
      effective.chunk_bytes == 0 ? kDefaultChunkBytes : effective.chunk_bytes;

  if (file_size == 0) {
    ::close(fd);
    return run_batch(effective.input_label, 0, effective,
                     [](BatchStreamDecoder& decoder) { decoder.feed(nullptr, 0); });
  }

  const bool mmap_mode =
      effective.use_mmap ||
      (!effective.use_read && chunk_size >= (32u << 20));
  if (!mmap_mode) {
    ::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
    auto read_range = [&](std::size_t offset, std::uint8_t* destination,
                          std::size_t wanted) -> std::size_t {
      ssize_t received = 0;
      do {
        received = ::pread(fd, destination, wanted, static_cast<off_t>(offset));
      } while (received < 0 && errno == EINTR);
      if (received < 0) {
        throw std::runtime_error("cannot read input '" + input_path + "': " +
                                 std::strerror(errno));
      }
      if (received == 0) {
        throw std::runtime_error("unexpected EOF while reading '" + input_path + "'");
      }
      return static_cast<std::size_t>(received);
    };

    BatchSummary summary = run_batch(
        effective.input_label, file_size, effective, [&](BatchStreamDecoder& decoder) {
          // For the low-memory boundary sizes, overlap the next pread with
          // histogram/output work on the current buffer. Tiny diagnostic
          // chunks stay synchronous so a one-byte feed does not create a
          // thread per byte.
          if (chunk_size >= (1u << 20) && chunk_size <= (16u << 20) &&
              file_size > chunk_size) {
            std::vector<std::uint8_t> current(chunk_size);
            std::vector<std::uint8_t> next(chunk_size);
            std::size_t offset = 0;
            std::size_t current_size = read_range(0, current.data(), chunk_size);
            while (true) {
              std::future<std::size_t> pending;
              const std::size_t next_offset = offset + current_size;
              if (next_offset < file_size) {
                const std::size_t wanted = std::min(chunk_size, file_size - next_offset);
                pending = std::async(std::launch::async,
                                     [&, next_offset, wanted]() {
                                       return read_range(next_offset, next.data(), wanted);
                                     });
              }
              decoder.feed(current.data(), current_size);
              if (!pending.valid()) {
                break;
              }
              const std::size_t next_size = pending.get();
              current.swap(next);
              offset = next_offset;
              current_size = next_size;
            }
          } else {
            std::vector<std::uint8_t> buffer(
                std::min(chunk_size, static_cast<std::size_t>(file_size)));
            std::size_t offset = 0;
            while (offset < file_size) {
              const std::size_t wanted = std::min(chunk_size, file_size - offset);
              const std::size_t received = read_range(offset, buffer.data(), wanted);
              decoder.feed(buffer.data(), received);
              offset += received;
            }
          }
        });
    ::close(fd);
    return summary;
  }

  void* mapping = ::mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (mapping == MAP_FAILED) {
    const std::string message = "cannot mmap input '" + input_path + "': " +
                                std::strerror(errno);
    ::close(fd);
    BatchSummary summary;
    summary.ok = false;
    summary.error = message;
    summary.input = effective.input_label;
    summary.output_dir = effective.output_dir;
    summary.chunk_bytes = effective.chunk_bytes;
    try {
      write_summary(summary);
    } catch (...) {
    }
    return summary;
  }

  ::madvise(mapping, file_size, MADV_SEQUENTIAL);
  const auto* bytes = static_cast<const std::uint8_t*>(mapping);
  BatchSummary summary = run_batch(
      effective.input_label, file_size, effective, [&](BatchStreamDecoder& decoder) {
        std::size_t offset = 0;
        while (offset < file_size) {
          const std::size_t take = std::min(chunk_size, file_size - offset);
          decoder.feed(bytes + offset, take);
          if ((offset % 4096u) == 0 && (take % 4096u) == 0) {
            ::madvise(const_cast<std::uint8_t*>(bytes) + offset, take, MADV_DONTNEED);
          }
          offset += take;
        }
      });
  ::munmap(mapping, file_size);
  ::close(fd);
  return summary;
}

BatchSummary BatchProcessor::process_bytes(const std::uint8_t* data, std::size_t size,
                                           const AnalyzeOptions& options,
                                           std::size_t feed_chunk_bytes) {
  AnalyzeOptions effective = options;
  if (effective.input_label.empty()) {
    effective.input_label = "<memory>";
  }
  const std::size_t chunk =
      feed_chunk_bytes == 0 ? kDefaultChunkBytes : feed_chunk_bytes;
  return run_batch(effective.input_label, size, effective,
                   [&](BatchStreamDecoder& decoder) {
                     std::size_t offset = 0;
                     while (offset < size) {
                       const std::size_t take = std::min(chunk, size - offset);
                       decoder.feed(data + offset, take);
                       offset += take;
                     }
                     if (size == 0) {
                       decoder.feed(nullptr, 0);
                     }
                   });
}

}  // namespace mycology
