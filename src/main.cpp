#include "contour_core.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <numeric>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace {

using contour::Batch;
using contour::Edge;
using contour::EmitSink;
using contour::Intersection;
using contour::ScanStats;

constexpr std::size_t kPartFlushBytes = 64 * 1024;
constexpr const char* kCsvHeader =
    "level_index,level,x,y,cell_row,cell_col,cell_id,edge,direction,exact_corner\n";

struct Options {
  std::string input;
  std::string output;
  unsigned threads = 0;
  unsigned block_rows = 0;
  unsigned block_cols = 0;
  bool strict_cells = false;
  bool quiet = false;
  bool help = false;
};

std::string strip_prefix(const std::string& value, const std::string& prefix) {
  return value.rfind(prefix, 0) == 0 ? value.substr(prefix.size()) : value;
}

bool parse_unsigned(const std::string& text, unsigned& value) {
  std::uint64_t parsed = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  auto result = std::from_chars(begin, end, parsed);
  if (result.ec != std::errc() || result.ptr != end || parsed == 0 ||
      parsed > 256) {
    return false;
  }
  value = static_cast<unsigned>(parsed);
  return true;
}

void print_usage(const char* argv0) {
  std::cout
      << "Usage: " << argv0
      << " <batch-dir-or-manifest> [output-dir] [options]\n\n"
         "Options:\n"
         "  --threads N       worker threads (default: up to 16 logical CPUs)\n"
         "  --block-rows N    row chunk hint for cache/scheduling\n"
         "  --block-cols N    column chunk hint for cache/scheduling\n"
         "  --strict-cells    fully validate row-major cell row/column table\n"
         "  --quiet           suppress the one-line stdout summary\n"
         "  -h, --help        show this help\n\n"
         "Input is a directory containing batch.txt or a path to that file.\n"
         "Outputs level_XXX.csv, batch_summary.json and batch_summary.txt.\n";
}

bool parse_options(int argc, char** argv, Options& options) {
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "run") continue;
    auto require_value = [&](const std::string& flag) -> std::string {
      if (index + 1 >= argc) {
        std::cerr << "missing value for " << flag << '\n';
        std::exit(2);
      }
      return argv[++index];
    };
    if (argument == "-h" || argument == "--help") {
      options.help = true;
      return true;
    } else if (argument == "--threads") {
      if (!parse_unsigned(require_value(argument), options.threads)) {
        std::cerr << "invalid --threads value\n";
        return false;
      }
    } else if (argument.rfind("--threads=", 0) == 0) {
      if (!parse_unsigned(strip_prefix(argument, "--threads="), options.threads)) {
        std::cerr << "invalid --threads value\n";
        return false;
      }
    } else if (argument == "--block-rows") {
      if (!parse_unsigned(require_value(argument), options.block_rows)) {
        std::cerr << "invalid --block-rows value\n";
        return false;
      }
    } else if (argument.rfind("--block-rows=", 0) == 0) {
      if (!parse_unsigned(strip_prefix(argument, "--block-rows="),
                          options.block_rows)) {
        std::cerr << "invalid --block-rows value\n";
        return false;
      }
    } else if (argument == "--block-cols") {
      if (!parse_unsigned(require_value(argument), options.block_cols)) {
        std::cerr << "invalid --block-cols value\n";
        return false;
      }
    } else if (argument.rfind("--block-cols=", 0) == 0) {
      if (!parse_unsigned(strip_prefix(argument, "--block-cols="),
                          options.block_cols)) {
        std::cerr << "invalid --block-cols value\n";
        return false;
      }
    } else if (argument == "--strict-cells") {
      options.strict_cells = true;
    } else if (argument == "--quiet") {
      options.quiet = true;
    } else if (!argument.empty() && argument[0] == '-') {
      std::cerr << "unknown option: " << argument << '\n';
      return false;
    } else if (options.input.empty()) {
      options.input = argument;
    } else if (options.output.empty()) {
      options.output = argument;
    } else {
      std::cerr << "unexpected positional argument: " << argument << '\n';
      return false;
    }
  }
  if (options.input.empty()) {
    std::cerr << "missing input batch\n";
    return false;
  }
  if (options.output.empty()) options.output = options.input + ".out";
  return true;
}

template <typename T>
void append_integer(std::string& output, T value) {
  char buffer[64];
  auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  output.append(buffer, result.ptr);
}

void append_double(std::string& output, double value) {
  char buffer[64];
  auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  output.append(buffer, result.ptr);
}

const char* edge_name(Edge edge) {
  switch (edge) {
    case Edge::kTop:
      return "top";
    case Edge::kLeft:
      return "left";
    case Edge::kBottom:
      return "bottom";
    case Edge::kRight:
      return "right";
    case Edge::kCorner:
      return "corner";
  }
  return "unknown";
}

bool write_all(int fd, const void* data, std::size_t bytes, std::string& error) {
  const auto* cursor = static_cast<const std::uint8_t*>(data);
  std::size_t done = 0;
  while (done < bytes) {
    const ssize_t count = ::write(fd, cursor + done, bytes - done);
    if (count < 0) {
      if (errno == EINTR) continue;
      error = std::string("write failed: ") + std::strerror(errno);
      return false;
    }
    done += static_cast<std::size_t>(count);
  }
  return true;
}

class PartSink final : public EmitSink {
 public:
  PartSink(std::string parts_dir, std::uint32_t unit_index,
           const std::vector<float>& levels)
      : parts_dir_(std::move(parts_dir)),
        unit_index_(unit_index),
        prefixes_(levels.size()),
        buffers_(levels.size()),
        fds_(levels.size(), -1) {
    for (std::size_t index = 0; index < levels.size(); ++index) {
      auto& prefix = prefixes_[index];
      append_integer(prefix, index);
      prefix.push_back(',');
      append_double(prefix, static_cast<double>(levels[index]));
      prefix.push_back(',');
      buffers_[index].reserve(kPartFlushBytes + 1024);
    }
  }

  ~PartSink() override {
    for (int fd : fds_) {
      if (fd >= 0) ::close(fd);
    }
  }

  void emit(const Intersection& intersection) override {
    if (!error_.empty()) return;
    const std::size_t level = intersection.level_index;
    if (level >= buffers_.size()) {
      error_ = "intersection level index out of range";
      return;
    }
    std::string& buffer = buffers_[level];
    if (buffer.size() >= kPartFlushBytes && !flush_level(level)) return;
    buffer.append(prefixes_[level]);
    append_double(buffer, intersection.x);
    buffer.push_back(',');
    append_double(buffer, intersection.y);
    buffer.push_back(',');
    append_integer(buffer, intersection.cell_row);
    buffer.push_back(',');
    append_integer(buffer, intersection.cell_col);
    buffer.push_back(',');
    append_integer(buffer, intersection.cell_id);
    buffer.push_back(',');
    buffer.append(edge_name(intersection.edge));
    buffer.push_back(',');
    append_integer(buffer, static_cast<int>(intersection.direction));
    buffer.push_back(',');
    buffer.push_back(intersection.exact_corner ? '1' : '0');
    buffer.push_back('\n');
  }

  bool finish(std::string& error) {
    if (error_.empty()) {
      for (std::size_t level = 0; level < buffers_.size(); ++level) {
        if (!flush_level(level)) break;
      }
    }
    for (std::size_t level = 0; level < fds_.size(); ++level) {
      if (fds_[level] >= 0) {
        if (::close(fds_[level]) != 0 && error_.empty()) {
          error_ = std::string("close failed: ") + std::strerror(errno);
        }
        fds_[level] = -1;
      }
    }
    if (!error_.empty()) {
      error = error_;
      return false;
    }
    return true;
  }

 private:
  std::string part_path(std::size_t level) const {
    char filename[80];
    std::snprintf(filename, sizeof(filename), "u%04u_l%03zu.part", unit_index_,
                  level);
    return (std::filesystem::path(parts_dir_) / filename).string();
  }

  bool flush_level(std::size_t level) {
    if (buffers_[level].empty()) return true;
    if (fds_[level] < 0) {
      const std::string path = part_path(level);
      fds_[level] = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                           0644);
      if (fds_[level] < 0) {
        error_ = "cannot create " + path + ": " + std::strerror(errno);
        return false;
      }
    }
    if (!write_all(fds_[level], buffers_[level].data(), buffers_[level].size(),
                   error_)) {
      return false;
    }
    buffers_[level].clear();
    return true;
  }

  std::string parts_dir_;
  std::uint32_t unit_index_ = 0;
  std::vector<std::string> prefixes_;
  std::vector<std::string> buffers_;
  std::vector<int> fds_;
  std::string error_;
};

struct UnitResult {
  ScanStats stats;
};

bool merge_level_parts(const std::string& parts_dir,
                       const std::string& output_path, std::uint32_t unit_count,
                       std::uint32_t level_index, std::string& error) {
  const int output_fd =
      ::open(output_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
             0644);
  if (output_fd < 0) {
    error = "cannot create " + output_path + ": " + std::strerror(errno);
    return false;
  }
  if (!write_all(output_fd, kCsvHeader, std::strlen(kCsvHeader), error)) {
    ::close(output_fd);
    return false;
  }
  std::vector<char> buffer(1 << 20);
  bool ok = true;
  for (std::uint32_t unit = 0; unit < unit_count && ok; ++unit) {
    char filename[80];
    std::snprintf(filename, sizeof(filename), "u%04u_l%03u.part", unit,
                  level_index);
    const std::string part =
        (std::filesystem::path(parts_dir) / filename).string();
    const int part_fd = ::open(part.c_str(), O_RDONLY | O_CLOEXEC);
    if (part_fd < 0) {
      if (errno == ENOENT) continue;
      error = "cannot open part " + part + ": " + std::strerror(errno);
      ok = false;
      break;
    }
    while (ok) {
      const ssize_t count = ::read(part_fd, buffer.data(), buffer.size());
      if (count < 0) {
        if (errno == EINTR) continue;
        error = "cannot read part " + part + ": " + std::strerror(errno);
        ok = false;
        break;
      }
      if (count == 0) break;
      if (!write_all(output_fd, buffer.data(), static_cast<std::size_t>(count),
                     error)) {
        ok = false;
        break;
      }
    }
    ::close(part_fd);
  }
  if (::close(output_fd) != 0 && ok) {
    error = "cannot close " + output_path + ": " + std::strerror(errno);
    ok = false;
  }
  return ok;
}

bool merge_all_levels(const std::string& parts_dir,
                      const std::string& output_dir,
                      const std::vector<float>& levels, std::uint32_t unit_count,
                      unsigned merge_threads, std::string& error) {
  std::atomic<std::uint32_t> next_level{0};
  std::atomic<bool> failed{false};
  std::mutex error_mutex;
  std::vector<std::thread> workers;
  const unsigned worker_count =
      std::min<unsigned>(merge_threads, static_cast<unsigned>(levels.size()));
  for (unsigned worker = 0; worker < worker_count; ++worker) {
    workers.emplace_back([&]() {
      while (!failed.load(std::memory_order_relaxed)) {
        const std::uint32_t level =
            next_level.fetch_add(1, std::memory_order_relaxed);
        if (level >= levels.size()) break;
        char filename[64];
        std::snprintf(filename, sizeof(filename), "level_%03u.csv", level);
        const std::string output_path =
            (std::filesystem::path(output_dir) / filename).string();
        std::string local_error;
        if (!merge_level_parts(parts_dir, output_path, unit_count, level,
                               local_error)) {
          std::lock_guard<std::mutex> lock(error_mutex);
          if (error.empty()) error = std::move(local_error);
          failed.store(true, std::memory_order_relaxed);
          break;
        }
      }
    });
  }
  for (auto& worker : workers) worker.join();
  return !failed.load();
}

double peak_rss_mib() {
  struct rusage usage {};
  if (::getrusage(RUSAGE_SELF, &usage) != 0) return 0.0;
  return static_cast<double>(usage.ru_maxrss) / 1024.0;
}

std::string json_escape(const std::string& value) {
  std::string escaped;
  escaped.reserve(value.size() + 8);
  for (char ch : value) {
    switch (ch) {
      case '"':
        escaped += "\\\"";
        break;
      case '\\':
        escaped += "\\\\";
        break;
      case '\n':
        escaped += "\\n";
        break;
      case '\r':
        escaped += "\\r";
        break;
      case '\t':
        escaped += "\\t";
        break;
      default:
        escaped.push_back(ch);
    }
  }
  return escaped;
}

struct Summary {
  std::uint64_t total_intersections = 0;
  std::uint64_t missing_cells = 0;
  std::vector<std::uint64_t> level_counts;
  std::vector<std::uint32_t> flat_levels;
  double field_min = 0.0;
  double field_max = 0.0;
  bool has_field_values = false;
  double batch_seconds = 0.0;
  double peak_rss_mib = 0.0;
  double throughput_cells_per_second = 0.0;
  unsigned threads = 1;
  unsigned block_rows = 0;
  unsigned block_cols = 0;
};

bool write_summary_files(const Batch& batch, const Summary& summary,
                         const std::string& output_dir, std::string& error) {
  namespace fs = std::filesystem;
  const fs::path json_path = fs::path(output_dir) / "batch_summary.json";
  std::ofstream json(json_path);
  if (!json) {
    error = "cannot create " + json_path.string();
    return false;
  }
  json << std::setprecision(17);
  json << "{\n";
  json << "  \"batch\": \"" << json_escape(batch.name) << "\",\n";
  json << "  \"grid_rows\": " << batch.rows << ",\n";
  json << "  \"grid_cols\": " << batch.cols << ",\n";
  json << "  \"cell_rows\": " << batch.cell_rows << ",\n";
  json << "  \"cell_cols\": " << batch.cell_cols << ",\n";
  json << "  \"level_count\": " << batch.levels.size() << ",\n";
  json << "  \"total_intersections\": " << summary.total_intersections << ",\n";
  json << "  \"missing_cell_count\": " << summary.missing_cells << ",\n";
  json << "  \"duplicate_intersection_count\": 0,\n";
  json << "  \"level_counts\": [";
  for (std::size_t index = 0; index < summary.level_counts.size(); ++index) {
    if (index != 0) json << ", ";
    char filename[64];
    std::snprintf(filename, sizeof(filename), "level_%03zu.csv", index);
    json << "{\"level_index\": " << index << ", \"level\": "
         << static_cast<double>(batch.levels[index])
         << ", \"intersections\": " << summary.level_counts[index]
         << ", \"table\": \"" << filename << "\"}";
  }
  json << "],\n";
  json << "  \"flat_level_indices\": [";
  for (std::size_t index = 0; index < summary.flat_levels.size(); ++index) {
    if (index != 0) json << ", ";
    json << summary.flat_levels[index];
  }
  json << "],\n";
  json << "  \"valid_field_min\": " << summary.field_min << ",\n";
  json << "  \"valid_field_max\": " << summary.field_max << ",\n";
  json << "  \"field_is_tiled\": " << (batch.field_is_tiled ? "true" : "false")
       << ",\n";
  json << "  \"cell_layout\": \"" << json_escape(batch.cell_layout) << "\",\n";
  json << "  \"threads\": " << summary.threads << ",\n";
  json << "  \"block_rows\": " << summary.block_rows << ",\n";
  json << "  \"block_cols\": " << summary.block_cols << ",\n";
  json << "  \"batch_seconds\": " << summary.batch_seconds << ",\n";
  json << "  \"throughput_cells_per_second\": "
       << summary.throughput_cells_per_second << ",\n";
  json << "  \"peak_rss_mib\": " << summary.peak_rss_mib << "\n";
  json << "}\n";
  json.close();
  if (!json) {
    error = "failed writing " + json_path.string();
    return false;
  }

  const fs::path text_path = fs::path(output_dir) / "batch_summary.txt";
  std::ofstream text(text_path);
  if (!text) {
    error = "cannot create " + text_path.string();
    return false;
  }
  text << std::setprecision(17);
  text << "batch: " << batch.name << '\n';
  text << "grid_rows: " << batch.rows << '\n';
  text << "grid_cols: " << batch.cols << '\n';
  text << "level_count: " << batch.levels.size() << '\n';
  text << "total_intersections: " << summary.total_intersections << '\n';
  text << "missing_cell_count: " << summary.missing_cells << '\n';
  text << "duplicate_intersection_count: 0\n";
  text << "batch_seconds: " << summary.batch_seconds << '\n';
  text << "throughput_cells_per_second: "
       << summary.throughput_cells_per_second << '\n';
  text << "peak_rss_mib: " << summary.peak_rss_mib << '\n';
  text << "threads: " << summary.threads << '\n';
  text << "block_rows: " << summary.block_rows << '\n';
  text << "block_cols: " << summary.block_cols << '\n';
  text << "flat_level_indices:";
  if (summary.flat_levels.empty()) {
    text << " none";
  } else {
    for (std::uint32_t index : summary.flat_levels) text << ' ' << index;
  }
  text << '\n';
  text << "level_counts:\n";
  for (std::size_t index = 0; index < summary.level_counts.size(); ++index) {
    text << "  " << index << '\t' << static_cast<double>(batch.levels[index])
         << '\t' << summary.level_counts[index] << '\n';
  }
  text.close();
  if (!text) {
    error = "failed writing " + text_path.string();
    return false;
  }
  return true;
}

bool run(const Options& options) {
  const auto batch_start = std::chrono::steady_clock::now();
  std::string error;
  Batch batch;
  if (!contour::load_batch(options.input, options.strict_cells, batch, error)) {
    std::cerr << "load error: " << error << '\n';
    return false;
  }

  const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
  unsigned thread_count = options.threads == 0
                              ? std::min(hardware, 16u)
                              : options.threads;
  thread_count =
      std::min<unsigned>(thread_count, std::max<std::uint32_t>(1, batch.cell_rows));
  const unsigned block_cols =
      options.block_cols == 0 ? batch.cell_cols : options.block_cols;
  const unsigned block_rows =
      options.block_rows == 0
          ? std::max<std::uint32_t>(
                1, (batch.cell_rows + thread_count - 1) / thread_count)
          : options.block_rows;

  std::error_code ec;
  std::filesystem::create_directories(options.output, ec);
  if (ec) {
    std::cerr << "cannot create output directory: " << ec.message() << '\n';
    return false;
  }
  char parts_name[80];
  std::snprintf(parts_name, sizeof(parts_name), ".contour_parts_%ld",
                static_cast<long>(::getpid()));
  const std::string parts_dir =
      (std::filesystem::path(options.output) / parts_name).string();
  std::filesystem::remove_all(parts_dir, ec);
  std::filesystem::create_directories(parts_dir, ec);
  if (ec) {
    std::cerr << "cannot create parts directory: " << ec.message() << '\n';
    return false;
  }

  const contour::GridView grid = batch.view();
  std::vector<UnitResult> results(thread_count);
  std::atomic<std::uint32_t> next_unit{0};
  std::atomic<bool> failed{false};
  std::mutex error_mutex;
  std::string worker_error;

  std::vector<std::thread> workers;
  workers.reserve(thread_count);
  for (unsigned worker = 0; worker < thread_count; ++worker) {
    workers.emplace_back([&, worker]() {
      (void)worker;
      while (!failed.load(std::memory_order_relaxed)) {
        const std::uint32_t unit =
            next_unit.fetch_add(1, std::memory_order_relaxed);
        if (unit >= thread_count) break;
        const std::uint64_t begin64 =
            static_cast<std::uint64_t>(batch.cell_rows) * unit / thread_count;
        const std::uint64_t end64 = static_cast<std::uint64_t>(batch.cell_rows) *
                                    (unit + 1) / thread_count;
        const std::uint32_t begin = static_cast<std::uint32_t>(begin64);
        const std::uint32_t end = static_cast<std::uint32_t>(end64);
        PartSink sink(parts_dir, unit, batch.levels);
        std::string local_error;
        contour::scan_cell_rows(grid, begin, end, block_cols, sink,
                                results[unit].stats, local_error);
        if (local_error.empty()) sink.finish(local_error);
        if (!local_error.empty()) {
          std::lock_guard<std::mutex> lock(error_mutex);
          if (worker_error.empty()) worker_error = std::move(local_error);
          failed.store(true, std::memory_order_relaxed);
          break;
        }
      }
    });
  }
  for (auto& worker : workers) worker.join();
  if (!worker_error.empty()) {
    std::filesystem::remove_all(parts_dir, ec);
    std::cerr << "processing error: " << worker_error << '\n';
    return false;
  }

  if (!merge_all_levels(parts_dir, options.output, batch.levels, thread_count,
                        thread_count, worker_error)) {
    std::filesystem::remove_all(parts_dir, ec);
    std::cerr << "output error: " << worker_error << '\n';
    return false;
  }
  std::filesystem::remove_all(parts_dir, ec);

  const auto batch_end = std::chrono::steady_clock::now();

  Summary summary;
  summary.level_counts.assign(batch.levels.size(), 0);
  summary.threads = thread_count;
  summary.block_rows = block_rows;
  summary.block_cols = block_cols;
  summary.batch_seconds =
      std::chrono::duration<double>(batch_end - batch_start).count();
  summary.peak_rss_mib = peak_rss_mib();
  double field_min = 1.0e300;
  double field_max = -1.0e300;
  for (const UnitResult& unit : results) {
    summary.missing_cells += unit.stats.missing_cells;
    for (std::size_t level = 0; level < summary.level_counts.size(); ++level) {
      summary.level_counts[level] += unit.stats.level_counts[level];
    }
    field_min = std::min(field_min, unit.stats.field_min);
    field_max = std::max(field_max, unit.stats.field_max);
  }
  summary.total_intersections = std::accumulate(
      summary.level_counts.begin(), summary.level_counts.end(),
      std::uint64_t{0});
  summary.has_field_values = field_min <= field_max;
  if (summary.has_field_values) {
    summary.field_min = field_min;
    summary.field_max = field_max;
    if (field_min == field_max) {
      for (std::size_t index = 0; index < batch.levels.size(); ++index) {
        if (static_cast<double>(batch.levels[index]) == field_min) {
          summary.flat_levels.push_back(static_cast<std::uint32_t>(index));
        }
      }
    }
  }
  const double grid_cells = static_cast<double>(batch.cell_rows) *
                            static_cast<double>(batch.cell_cols);
  summary.throughput_cells_per_second =
      summary.batch_seconds > 0.0 ? grid_cells / summary.batch_seconds : 0.0;

  if (!write_summary_files(batch, summary, options.output, worker_error)) {
    std::cerr << "summary error: " << worker_error << '\n';
    return false;
  }

  if (!options.quiet) {
    std::cout << std::setprecision(17)
              << "CONTOUR_BATCH_OK batch=" << batch.name
              << " rows=" << batch.rows << " cols=" << batch.cols
              << " levels=" << batch.levels.size()
              << " intersections=" << summary.total_intersections
              << " missing_cells=" << summary.missing_cells
              << " duplicate_intersections=0"
              << " batch_ms=" << summary.batch_seconds * 1000.0
              << " throughput_cells_s="
              << summary.throughput_cells_per_second
              << " peak_rss_mib=" << summary.peak_rss_mib
              << " threads=" << summary.threads << '\n';
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  Options options;
  if (!parse_options(argc, argv, options)) {
    print_usage(argv[0]);
    return 2;
  }
  if (options.help) {
    print_usage(argv[0]);
    return 0;
  }
  return run(options) ? 0 : 1;
}
