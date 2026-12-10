#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "batch_format.h"

namespace fs = std::filesystem;
using namespace blade;

namespace {

using Clock = std::chrono::steady_clock;

double elapsedMs(Clock::time_point begin, Clock::time_point end) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count() /
         1'000'000.0;
}

std::string formatNumber(double value, int precision = 17) {
  if (!std::isfinite(value)) return "null";
  std::ostringstream out;
  out << std::setprecision(precision) << value;
  return out.str();
}

std::string sanitizeTsv(const std::string& value) {
  std::string result;
  result.reserve(value.size());
  for (char ch : value) {
    if (ch == '\t' || ch == '\n' || ch == '\r') result.push_back('_');
    else result.push_back(ch);
  }
  return result;
}

std::string stripPrefix(const std::string& argument, const std::string& prefix) {
  const std::string& p = prefix;
  if (argument.rfind(p, 0) == 0) return argument.substr(p.size());
  return argument;
}

struct Options {
  std::string input;
  std::string output_dir;
  std::string report_name = "batch_report.json";
  std::string solution_name = "solutions.bls";
  std::string summary_name = "batch_summary.tsv";
  unsigned threads = 0;
  std::uint32_t queue_cap = 0;
  bool help = false;
};

void printUsage(const char* argv0) {
  std::cout <<
      "Usage: " << argv0 << " <batch.blb> [output-dir] [options]\n"
      "Options:\n"
      "  --output-dir DIR      Write report/solutions/summary into DIR\n"
      "  --threads N           Worker threads (default: physical CPU cores, max 16)\n"
      "  --queue-cap N         Legacy flag, accepted for compatibility\n"
      "  --chunk-models N      Alias for --queue-cap (legacy flag)\n"
      "  --report-name NAME     JSON report file name (default batch_report.json)\n"
      "  --solution-name NAME  Binary solution file name (default solutions.bls)\n"
      "  --summary-name NAME  TSV summary file name (default batch_summary.tsv)\n"
      "  -h, --help            Show this help\n";
}

bool parseOptions(int argc, char** argv, Options& options) {
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    auto requireValue = [&](const std::string& flag) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << "missing value for " << flag << '\n';
        std::exit(2);
      }
      return argv[++i];
    };
    auto parseUnsigned = [&](const std::string& text) -> unsigned {
      try {
        const unsigned long value = std::stoul(text);
        return static_cast<unsigned>(std::clamp<unsigned long>(value, 1, 1024));
      } catch (...) {
        std::cerr << "invalid numeric option value: " << text << '\n';
        std::exit(2);
      }
    };
    if (argument == "-h" || argument == "--help") {
      options.help = true;
      return true;
    } else if (argument == "--output-dir") {
      options.output_dir = requireValue(argument);
    } else if (argument.rfind("--output-dir=", 0) == 0) {
      options.output_dir = stripPrefix(argument, "--output-dir=");
    } else if (argument == "--threads") {
      options.threads = parseUnsigned(requireValue(argument));
    } else if (argument.rfind("--threads=", 0) == 0) {
      options.threads = parseUnsigned(stripPrefix(argument, "--threads="));
    } else if (argument == "--queue-cap" || argument == "--chunk-models") {
      options.queue_cap =
          static_cast<std::uint32_t>(parseUnsigned(requireValue(argument)));
    } else if (argument.rfind("--queue-cap=", 0) == 0 ||
               argument.rfind("--chunk-models=", 0) == 0) {
      const std::string prefix =
          argument.rfind("--queue-cap=", 0) == 0 ? "--queue-cap="
                                                  : "--chunk-models=";
      options.queue_cap =
          static_cast<std::uint32_t>(parseUnsigned(stripPrefix(argument, prefix)));
    } else if (argument == "--report-name") {
      options.report_name = requireValue(argument);
    } else if (argument == "--solution-name") {
      options.solution_name = requireValue(argument);
    } else if (argument == "--summary-name") {
      options.summary_name = requireValue(argument);
    } else if (!argument.empty() && argument[0] == '-') {
      std::cerr << "unknown option: " << argument << '\n';
      return false;
    } else if (options.input.empty()) {
      options.input = argument;
    } else if (options.output_dir.empty()) {
      options.output_dir = argument;
    } else {
      std::cerr << "unexpected positional argument: " << argument << '\n';
      return false;
    }
  }
  return !options.input.empty();
}

struct ModelReport {
  std::uint32_t index = 0;
  std::string model_id;
  SolveStatus status = SolveStatus::InvalidModel;
  bool solvable = false;
  double residual = 0.0;
  std::string reason;
  std::uint32_t node_count = 0;
  std::uint8_t half_width = 0;
  int refinement_iterations = 0;
  double minimum_diagonal_row_ratio = 0.0;
  double minimum_pivot_scale_ratio = 0.0;
  std::uint64_t solution_offset = 0;
};

struct TimingInfo {
  double pipeline_ms = 0.0;
  double process_wall_ms = 0.0;
  double scan_ms = 0.0;
  double read_raw_ms = 0.0;
  double decode_cpu_ms = 0.0;
  double solve_cpu_ms = 0.0;
  double write_ms = 0.0;
  unsigned threads = 1;
  std::uint32_t queue_cap = 0;
};

// Everything a worker produces for one model.  The BLDSOL record bytes are
// pre-serialized so the ordered writer only issues one write() per record.
struct JobOutput {
  std::uint32_t index = 0;
  std::string model_id;
  std::uint32_t node_count = 0;
  std::uint8_t half_width = 0;
  SolveStatus status = SolveStatus::InvalidModel;
  double residual = 0.0;
  std::string reason;
  int refinement_iterations = 0;
  double minimum_diagonal_row_ratio = 0.0;
  double minimum_pivot_scale_ratio = 1.0;
  std::string wire;
};

long peakRssKib() {
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) != 0) return -1;
  return usage.ru_maxrss;
}

int readSysfsInt(const std::string& path) {
  FILE* file = std::fopen(path.c_str(), "r");
  if (file == nullptr) return -1;
  int value = -1;
  if (std::fscanf(file, "%d", &value) != 1) value = -1;
  std::fclose(file);
  return value;
}

// Prefer the number of physical cores (sysfs topology); fall back to the
// logical concurrency count.  The band kernel is compute-bound and SMT gives
// little benefit for the FP-heavy elimination, so physical cores are the
// default on mixed-size batches.
unsigned detectPhysicalThreads() {
  std::set<unsigned> physical_cores;
  DIR* cpu_directory = ::opendir("/sys/devices/system/cpu");
  if (cpu_directory != nullptr) {
    struct dirent* entry = nullptr;
    while ((entry = ::readdir(cpu_directory)) != nullptr) {
      const std::string name = entry->d_name;
      if (name.rfind("cpu", 0) != 0 || name.size() <= 3) continue;
      bool digits_only = true;
      for (char ch : name.substr(3)) {
        if (ch < '0' || ch > '9') digits_only = false;
      }
      if (!digits_only) continue;
      const std::string topology =
          "/sys/devices/system/cpu/" + name + "/topology/";
      const int package = readSysfsInt(topology + "physical_package_id");
      const int core = readSysfsInt(topology + "core_id");
      if (core >= 0) {
        const unsigned package_id = package < 0 ? 0u : static_cast<unsigned>(package);
        physical_cores.insert((package_id << 16) | static_cast<unsigned>(core));
      }
    }
    ::closedir(cpu_directory);
  }
  if (!physical_cores.empty()) {
    return static_cast<unsigned>(std::min<std::size_t>(physical_cores.size(), 16));
  }
  const unsigned hardware_threads = std::thread::hardware_concurrency();
  return hardware_threads != 0 ? hardware_threads : 4;
}

// Ordered completion slots.  Workers publish job index results; the main
// thread consumes indices 0..count-1 in order and streams the solution file.
class CompletionSlots {
 public:
  explicit CompletionSlots(std::uint32_t count) : slots_(count) {}

  void publish(std::unique_ptr<JobOutput> job) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      slots_[job->index] = std::move(job);
    }
    cv_.notify_all();
  }

  // Waits until slot index is published or the pipeline is aborted.
  const JobOutput* waitFor(std::uint32_t index, std::string& abort_message) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&]() { return slots_[index] != nullptr || aborted_.load(); });
    if (slots_[index] != nullptr) return slots_[index].get();
    std::lock_guard<std::mutex> error_lock(error_mutex_);
    abort_message = abort_message_;
    return nullptr;
  }

  void release(std::uint32_t index) {
    std::lock_guard<std::mutex> lock(mutex_);
    slots_[index].reset();
  }

  void abort(const std::string& message) {
    {
      std::lock_guard<std::mutex> error_lock(error_mutex_);
      abort_message_ = message;
    }
    aborted_.store(true);
    cv_.notify_all();
  }

  bool aborted() const { return aborted_.load(); }

 private:
  std::mutex mutex_;
  std::mutex error_mutex_;
  std::condition_variable cv_;
  std::vector<std::unique_ptr<JobOutput>> slots_;
  std::atomic<bool> aborted_{false};
  std::string abort_message_;
};

int writeSummary(const fs::path& path, const std::vector<ModelReport>& reports,
                const TimingInfo& timing, long peak_rss_kib) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    std::cerr << "cannot write summary: " << path << '\n';
    return 1;
  }
  out << "index\tmodel_id\tstatus\tsolvable\trelative_residual\thalf_width\t"
         "node_count\trefinement\tmin_diag_row_ratio\tmin_pivot_scale_ratio\t"
         "solution_offset\treason\n";
  for (const ModelReport& report : reports) {
    out << report.index << '\t' << sanitizeTsv(report.model_id) << '\t'
        << statusName(report.status) << '\t'
        << (report.solvable ? "true" : "false") << '\t';
    if (std::isfinite(report.residual) && report.residual > 0.0) {
      out << formatNumber(report.residual, 12);
    } else {
      out << "NA";
    }
    out << '\t' << static_cast<unsigned>(report.half_width) << '\t'
        << report.node_count << '\t' << report.refinement_iterations << '\t'
        << formatNumber(report.minimum_diagonal_row_ratio, 8) << '\t'
        << formatNumber(report.minimum_pivot_scale_ratio, 8) << '\t'
        << report.solution_offset << '\t' << sanitizeTsv(report.reason) << '\n';
  }
  out << "# batch_ms=" << formatNumber(timing.pipeline_ms, 3)
      << " scan_index_ms=" << formatNumber(timing.scan_ms, 3)
      << " read_raw_ms=" << formatNumber(timing.read_raw_ms, 3)
      << " load_cpu_ms=" << formatNumber(timing.decode_cpu_ms, 3)
      << " solve_cpu_ms=" << formatNumber(timing.solve_cpu_ms, 3)
      << " solution_write_ms=" << formatNumber(timing.write_ms, 3)
      << " peak_rss_kib=" << peak_rss_kib << " threads=" << timing.threads
      << " queue_cap=" << timing.queue_cap << '\n';
  return out.good() ? 0 : 1;
}

int writeReport(const fs::path& path, const Options& options,
                const BatchHeader& header, const std::vector<ModelReport>& reports,
                const TimingInfo& timing, long peak_rss_kib) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    std::cerr << "cannot write report: " << path << '\n';
    return 1;
  }
  const std::uint32_t solved = static_cast<std::uint32_t>(
      std::count_if(reports.begin(), reports.end(), [](const ModelReport& item) {
        return item.solvable;
      }));
  std::array<std::uint32_t, 5> status_counts{};
  for (const ModelReport& report : reports) {
    status_counts[static_cast<std::size_t>(report.status)]++;
  }

  out << "{\n";
  out << "  \"format\": \"blade-batch-report/1\",\n";
  out << "  \"input\": \"" << jsonEscape(options.input) << "\",\n";
  out << "  \"solution_file\": \"" << jsonEscape(options.solution_name) << "\",\n";
  out << "  \"summary_file\": \"" << jsonEscape(options.summary_name) << "\",\n";
  out << "  \"model_count\": " << header.model_count << ",\n";
  out << "  \"reported_count\": " << reports.size() << ",\n";
  out << "  \"solvable_count\": " << solved << ",\n";
  out << "  \"unsolvable_count\": " << (reports.size() - solved) << ",\n";
  out << "  \"status_counts\": {\n";
  for (int i = 0; i < 5; ++i) {
    out << "    \"" << statusName(static_cast<SolveStatus>(i)) << "\": "
        << status_counts[i] << (i == 4 ? "\n" : ",\n");
  }
  out << "  },\n";
  out << "  \"timing_ms\": {\n";
  out << "    \"batch_pipeline\": " << formatNumber(timing.pipeline_ms, 6) << ",\n";
  out << "    \"batch_compute\": " << formatNumber(timing.pipeline_ms, 6) << ",\n";
  out << "    \"process_wall\": " << formatNumber(timing.process_wall_ms, 6) << ",\n";
  out << "    \"scan_index\": " << formatNumber(timing.scan_ms, 6) << ",\n";
  out << "    \"read_raw\": " << formatNumber(timing.read_raw_ms, 6) << ",\n";
  out << "    \"read_decode\": " << formatNumber(timing.decode_cpu_ms, 6) << ",\n";
  out << "    \"decode_cpu\": " << formatNumber(timing.decode_cpu_ms, 6) << ",\n";
  out << "    \"parallel_load_cpu_sum\": " << formatNumber(timing.decode_cpu_ms, 6)
      << ",\n";
  out << "    \"solve_cpu\": " << formatNumber(timing.solve_cpu_ms, 6) << ",\n";
  out << "    \"solution_write\": " << formatNumber(timing.write_ms, 6) << ",\n";
  out << "    \"report_write\": 0.0\n";
  out << "  },\n";
  out << "  \"peak_rss_kib\": " << peak_rss_kib << ",\n";
  out << "  \"peak_rss_mib\": " << formatNumber(peak_rss_kib / 1024.0, 3) << ",\n";
  out << "  \"threads\": " << timing.threads << ",\n";
  out << "  \"scheduling\": \"atomic-index work stealing with ordered output\",\n";
  out << "  \"queue_capacity\": " << timing.queue_cap << ",\n";
  out << "  \"chunk_models\": " << timing.queue_cap << ",\n";
  out << "  \"residual_limit\": 1e-10,\n";
  out << "  \"residual_norm\": \"model-provided weighted two-norm denominator\",\n";
  out << "  \"models\": [\n";
  for (std::size_t i = 0; i < reports.size(); ++i) {
    const ModelReport& report = reports[i];
    out << "    {";
    out << "\"index\": " << report.index << ", ";
    out << "\"model_id\": \"" << jsonEscape(report.model_id) << "\", ";
    out << "\"status\": \"" << statusName(report.status) << "\", ";
    out << "\"solvable\": " << (report.solvable ? "true" : "false") << ", ";
    if (std::isfinite(report.residual) && report.residual > 0.0) {
      out << "\"relative_residual\": " << formatNumber(report.residual, 17) << ", ";
    } else {
      out << "\"relative_residual\": null, ";
    }
    out << "\"half_width\": " << static_cast<unsigned>(report.half_width) << ", ";
    out << "\"node_count\": " << report.node_count << ", ";
    out << "\"refinement_iterations\": " << report.refinement_iterations << ", ";
    out << "\"minimum_diagonal_row_ratio\": "
        << formatNumber(report.minimum_diagonal_row_ratio, 12) << ", ";
    out << "\"minimum_pivot_scale_ratio\": "
        << formatNumber(report.minimum_pivot_scale_ratio, 12) << ", ";
    out << "\"solution_offset\": " << report.solution_offset << ", ";
    out << "\"reason\": \"" << jsonEscape(report.reason) << "\"";
    out << "}" << (i + 1 == reports.size() ? "\n" : ",\n");
  }
  out << "  ]\n}\n";
  return out.good() ? 0 : 1;
}

int runBatch(const Options& options) {
  const auto process_start = Clock::now();

#if defined(__GLIBC__)
  mallopt(M_ARENA_MAX, 2);
#endif

  int input_fd = ::open(options.input.c_str(), O_RDONLY);
  if (input_fd < 0) {
    std::cerr << "cannot open batch file: " << options.input << ": "
              << std::strerror(errno) << '\n';
    return 2;
  }

  fs::path input_path(options.input);
  fs::path output_dir =
      options.output_dir.empty()
          ? input_path.parent_path() / (input_path.stem().string() + ".blade-out")
          : fs::path(options.output_dir);
  std::error_code directory_error;
  fs::create_directories(output_dir, directory_error);
  if (directory_error) {
    std::cerr << "cannot create output directory " << output_dir << ": "
              << directory_error.message() << '\n';
    ::close(input_fd);
    return 2;
  }

  const unsigned hardware_threads = std::thread::hardware_concurrency();
  unsigned worker_count =
      options.threads == 0 ? detectPhysicalThreads() : options.threads;
  worker_count = std::max<unsigned>(1,
      std::min<unsigned>(worker_count, hardware_threads ? hardware_threads : 16));
  const std::uint32_t queue_cap =
      options.queue_cap != 0
          ? std::max<std::uint32_t>(1, std::min<std::uint32_t>(options.queue_cap, 512))
          : static_cast<std::uint32_t>(worker_count);

  const fs::path solution_path = output_dir / options.solution_name;
  int solution_fd = ::open(solution_path.string().c_str(),
                           O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (solution_fd < 0) {
    std::cerr << "cannot create solution file " << solution_path << ": "
              << std::strerror(errno) << '\n';
    ::close(input_fd);
    return 2;
  }

  BatchHeader header;
  std::vector<RecordLocation> records;
  std::string scan_error;
  double scan_ms = 0.0;

  const auto batch_start = Clock::now();
  {
    const auto scan_begin = Clock::now();
    if (!scanBatchFile(input_fd, header, records, scan_error)) {
      scan_ms = elapsedMs(scan_begin, Clock::now());
      std::cerr << scan_error << '\n';
      ::close(solution_fd);
      ::close(input_fd);
      return 2;
    }
    scan_ms = elapsedMs(scan_begin, Clock::now());
  }

  if (header.model_count == 0 || header.model_count > 2000 ||
      records.size() != header.model_count) {
    std::cerr << "batch model count is outside 1..2000: " << header.model_count
              << '\n';
    ::close(solution_fd);
    ::close(input_fd);
    return 2;
  }
  const std::uint32_t model_count = header.model_count;
  worker_count = std::max<unsigned>(1, std::min<unsigned>(worker_count, model_count));

  std::string io_error;
  const std::string solution_header = encodeSolutionHeader(model_count);
  if (!writeAllFd(solution_fd, solution_header.data(), solution_header.size(),
                   io_error)) {
    std::cerr << "cannot write solution header: " << io_error << '\n';
    ::close(solution_fd);
    ::close(input_fd);
    return 2;
  }

  CompletionSlots slots(model_count);
  std::atomic<std::uint32_t> next_index{0};
  std::atomic<bool> cancel{false};
  std::vector<double> worker_load_ms(worker_count, 0.0);
  std::vector<double> worker_solve_ms(worker_count, 0.0);

  std::vector<std::thread> workers;
  workers.reserve(worker_count);
  for (unsigned worker = 0; worker < worker_count; ++worker) {
    workers.emplace_back([&, worker]() {
      ModelInput model;
      BandEngine engine;
      double load_ms = 0.0;
      double solve_ms = 0.0;
      for (;;) {
        const std::uint32_t index =
            next_index.fetch_add(1, std::memory_order_relaxed);
        if (index >= model_count || cancel.load(std::memory_order_relaxed)) break;

        const RecordLocation& location = records[index];
        const auto load_begin = Clock::now();
        std::string load_error;
        if (!loadModelRecord(input_fd, location, model, load_error)) {
          load_ms += elapsedMs(load_begin, Clock::now());
          slots.abort("load failed at model index " + std::to_string(index) +
                      ": " + load_error);
          cancel.store(true, std::memory_order_relaxed);
          break;
        }
        load_ms += elapsedMs(load_begin, Clock::now());

        const auto solve_begin = Clock::now();
        SolveResult solve_result = engine.solve(model);
        solve_ms += elapsedMs(solve_begin, Clock::now());

        auto job = std::make_unique<JobOutput>();
        job->index = index;
        job->model_id = std::move(model.model_id);
        job->node_count = model.node_count;
        job->half_width = model.half_width;
        job->status = solve_result.status;
        job->residual = solve_result.relative_residual;
        job->reason = solve_result.reason;
        job->refinement_iterations = solve_result.refinement_iterations;
        job->minimum_diagonal_row_ratio =
            solve_result.minimum_diagonal_row_ratio;
        job->minimum_pivot_scale_ratio =
            solve_result.minimum_pivot_scale_ratio;
        job->wire = encodeSolutionRecord(index, job->model_id, job->node_count,
                                         solve_result);
        if (job->wire.empty()) {
          slots.abort("solution record encoding failed at model index " +
                      std::to_string(index));
          cancel.store(true, std::memory_order_relaxed);
          break;
        }
        slots.publish(std::move(job));
      }
      worker_load_ms[worker] = load_ms;
      worker_solve_ms[worker] = solve_ms;
    });
  }

  std::vector<ModelReport> reports;
  reports.reserve(model_count);
  double solution_write_ms = 0.0;
  std::uint64_t solution_offset = kSolutionHeaderSize;
  bool pipeline_failed = false;
  std::string pipeline_error;

  for (std::uint32_t index = 0; index < model_count; ++index) {
    std::string abort_message;
    const JobOutput* job = slots.waitFor(index, abort_message);
    if (job == nullptr) {
      pipeline_failed = true;
      pipeline_error = abort_message.empty() ? "pipeline aborted" : abort_message;
      cancel.store(true, std::memory_order_relaxed);
      break;
    }

    const auto write_begin = Clock::now();
    if (!writeAllFd(solution_fd, job->wire.data(), job->wire.size(), io_error)) {
      pipeline_failed = true;
      pipeline_error = "writing solution record index " + std::to_string(index) +
                        ": " + io_error;
      slots.abort(pipeline_error);
      cancel.store(true, std::memory_order_relaxed);
      break;
    }
    solution_write_ms += elapsedMs(write_begin, Clock::now());

    ModelReport report;
    report.index = index;
    report.model_id = job->model_id;
    report.status = job->status;
    report.solvable = isSolvable(job->status);
    report.residual = job->residual;
    report.reason = job->reason;
    report.node_count = job->node_count;
    report.half_width = job->half_width;
    report.refinement_iterations = job->refinement_iterations;
    report.minimum_diagonal_row_ratio = job->minimum_diagonal_row_ratio;
    report.minimum_pivot_scale_ratio = job->minimum_pivot_scale_ratio;
    report.solution_offset = solution_offset;
    solution_offset += job->wire.size();
    reports.push_back(std::move(report));

    slots.release(index);
  }

  for (std::thread& worker : workers) {
    if (worker.joinable()) worker.join();
  }

  if (::close(solution_fd) != 0 && !pipeline_failed) {
    pipeline_failed = true;
    pipeline_error = std::string("closing solution file: ") + std::strerror(errno);
  }
  ::close(input_fd);

  const auto batch_end = Clock::now();

  if (pipeline_failed) {
    std::cerr << "batch pipeline failed: " << pipeline_error << '\n';
    return 3;
  }
  if (slots.aborted()) {
    std::cerr << "batch pipeline aborted\n";
    return 3;
  }
  if (reports.size() != model_count) {
    std::cerr << "report count mismatch: " << reports.size() << " != "
              << model_count << '\n';
    return 3;
  }

  TimingInfo timing;
  timing.pipeline_ms = elapsedMs(batch_start, batch_end);
  timing.process_wall_ms = elapsedMs(process_start, Clock::now());
  timing.scan_ms = scan_ms;
  timing.read_raw_ms = scan_ms;
  for (double value : worker_load_ms) timing.decode_cpu_ms += value;
  for (double value : worker_solve_ms) timing.solve_cpu_ms += value;
  timing.write_ms = solution_write_ms;
  timing.threads = worker_count;
  timing.queue_cap = queue_cap;

  const long peak_rss_kib = peakRssKib();

  const fs::path summary_path = output_dir / options.summary_name;
  if (writeSummary(summary_path, reports, timing, peak_rss_kib) != 0) {
    return 5;
  }
  const fs::path report_path = output_dir / options.report_name;
  if (writeReport(report_path, options, header, reports, timing,
                  peak_rss_kib) != 0) {
    return 5;
  }
  const std::uint32_t solved = static_cast<std::uint32_t>(
      std::count_if(reports.begin(), reports.end(), [](const ModelReport& item) {
        return item.solvable;
      }));
  std::cout << "BLADE_BATCH ok input=" << options.input
            << " models=" << header.model_count << " solved=" << solved
            << " unsolvable=" << (header.model_count - solved)
            << " batch_ms=" << std::fixed << std::setprecision(3)
            << timing.pipeline_ms
            << " scan_ms=" << std::setprecision(3) << timing.scan_ms
            << " read_raw_ms=" << std::setprecision(3) << timing.read_raw_ms
            << " load_cpu_ms=" << std::setprecision(3) << timing.decode_cpu_ms
            << " solve_cpu_ms=" << std::setprecision(3) << timing.solve_cpu_ms
            << " write_ms=" << std::setprecision(3) << timing.write_ms
            << " peak_rss_mib=" << std::setprecision(2)
            << (peak_rss_kib / 1024.0)
            << " threads=" << worker_count << " queue_cap=" << queue_cap
            << " report=" << report_path.string()
            << " solutions=" << solution_path.string() << '\n';
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Options options;
  if (!parseOptions(argc, argv, options)) {
    printUsage(argv[0]);
    return 2;
  }
  if (options.help) {
    printUsage(argv[0]);
    return 0;
  }
  try {
    return runBatch(options);
  } catch (const std::exception& error) {
    std::cerr << "fatal: " << error.what() << '\n';
    return 1;
  }
}
