#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <sys/resource.h>

#include "diffraction/io.hpp"
#include "diffraction/json.hpp"
#include "diffraction/model.hpp"
#include "diffraction/scorer.hpp"

namespace {

using diffraction::BatchIndexResult;
using diffraction::Json;
using diffraction::ReferenceCandidate;
using diffraction::ScoredCandidate;

class ThreadPool {
 public:
  explicit ThreadPool(std::size_t worker_count) {
    if (worker_count == 0) worker_count = 1;
    workers_.reserve(worker_count);
    for (std::size_t i = 0; i < worker_count; ++i) {
      workers_.emplace_back([this]() { workerLoop(); });
    }
  }

  template <typename Function>
  auto submit(Function&& function) -> std::future<typename std::invoke_result<Function>::type> {
    using Result = typename std::invoke_result<Function>::type;
    auto task = std::make_shared<std::packaged_task<Result()>>(std::forward<Function>(function));
    std::future<Result> future = task->get_future();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      tasks_.emplace_back([task]() { (*task)(); });
    }
    condition_.notify_one();
    return future;
  }

  ~ThreadPool() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    condition_.notify_all();
    for (std::thread& worker : workers_) {
      if (worker.joinable()) worker.join();
    }
  }

 private:
  void workerLoop() {
    for (;;) {
      std::function<void()> task;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        condition_.wait(lock, [this]() { return stopping_ || !tasks_.empty(); });
        if (tasks_.empty()) return;
        task = std::move(tasks_.front());
        tasks_.pop_front();
      }
      task();
    }
  }

  std::vector<std::thread> workers_;
  std::mutex mutex_;
  std::condition_variable condition_;
  std::deque<std::function<void()>> tasks_;
  bool stopping_ = false;
};

struct Options {
  std::string input;
  std::string output;
  std::string reference;
  std::size_t top_k = 0;
  unsigned threads = 0;
  bool no_reference_check = false;
  bool quiet = false;
  bool help = false;
};

struct Outcome {
  BatchIndexResult result;
  std::string reference_status = "not_checked";
  double max_abs_score_error = 0.0;
  std::vector<std::string> missing_reflections;
  std::vector<std::string> extra_reflections;
};

using ReferenceMap = std::unordered_map<std::string, std::vector<ReferenceCandidate>>;

void printUsage(const char* argv0) {
  std::cout
      << "Usage: " << argv0 << " [run] [INPUT] [OUTPUT] [options]\n"
      << "  -i, --input PATH          Corpus JSONL or a JSON array file\n"
      << "  -o, --output PATH         Result JSON file; '-' means stdout (default '-')\n"
      << "  -r, --reference PATH      High-precision reference JSONL/JSON\n"
      << "  -k, --top-k N             Default retained candidates per index (default 8)\n"
      << "  -j, --threads N           Worker threads (default: hardware concurrency, max 16)\n"
      << "      --no-auto-reference   Do not auto-discover reference.jsonl beside the corpus\n"
      << "      --no-reference-check  Ignore any reference file\n"
      << "      --quiet               Suppress informational diagnostics\n"
      << "  -h, --help                Show this help\n";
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
    auto parseUnsigned = [&](const std::string& value, const std::string& flag) -> unsigned long {
      try {
        std::size_t consumed = 0;
        const unsigned long parsed = std::stoul(value, &consumed);
        if (consumed != value.size()) throw std::invalid_argument("trailing characters");
        return parsed;
      } catch (const std::exception&) {
        std::cerr << "invalid value for " << flag << ": " << value << '\n';
        std::exit(2);
      }
    };

    if (argument == "-h" || argument == "--help") {
      options.help = true;
      return true;
    } else if (argument == "run") {
      continue;
    } else if (argument == "-i" || argument == "--input") {
      options.input = requireValue(argument);
    } else if (argument.rfind("--input=", 0) == 0) {
      options.input = argument.substr(8);
    } else if (argument == "-o" || argument == "--output") {
      options.output = requireValue(argument);
    } else if (argument.rfind("--output=", 0) == 0) {
      options.output = argument.substr(9);
    } else if (argument == "-r" || argument == "--reference") {
      options.reference = requireValue(argument);
    } else if (argument.rfind("--reference=", 0) == 0) {
      options.reference = argument.substr(12);
    } else if (argument == "-k" || argument == "--top-k") {
      options.top_k = static_cast<std::size_t>(parseUnsigned(requireValue(argument), argument));
    } else if (argument.rfind("--top-k=", 0) == 0) {
      options.top_k = static_cast<std::size_t>(parseUnsigned(argument.substr(8), "--top-k"));
    } else if (argument == "-j" || argument == "--threads") {
      options.threads = static_cast<unsigned>(parseUnsigned(requireValue(argument), argument));
    } else if (argument.rfind("--threads=", 0) == 0) {
      options.threads = static_cast<unsigned>(parseUnsigned(argument.substr(10), "--threads"));
    } else if (argument == "--no-auto-reference") {
      options.no_reference_check = true;
    } else if (argument == "--no-reference-check") {
      options.no_reference_check = true;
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
  if (options.top_k > 1'000'000) {
    std::cerr << "--top-k is unreasonably large\n";
    return false;
  }
  return true;
}

long peakRssKib() {
  {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
      if (line.rfind("VmHWM:", 0) == 0) {
        std::size_t pos = 6;
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
        try {
          return static_cast<long>(std::stol(line.substr(pos)));
        } catch (const std::exception&) {
          break;
        }
      }
    }
  }
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) != 0) return -1;
  return usage.ru_maxrss;
}

std::string boundaryJson(const diffraction::BoundaryFlags& flags) {
  std::string out = "[";
  bool first = true;
  auto add = [&](const char* value) {
    if (!first) out.push_back(',');
    first = false;
    out.push_back('"');
    out += value;
    out.push_back('"');
  };
  if (flags.all_zero) add("all_zero");
  if (flags.single_nonzero) add("single_nonzero");
  if (flags.repeated_intensity) add("repeated_intensity");
  out.push_back(']');
  return out;
}

void compareReference(Outcome& outcome, const ReferenceMap& reference) {
  if (outcome.result.decision == "undeterminable" || outcome.result.candidates.empty()) {
    outcome.reference_status = "not_checked";
    return;
  }
  const auto found = reference.find(outcome.result.index_id);
  if (found == reference.end()) {
    outcome.reference_status = "absent";
    return;
  }
  const std::vector<ReferenceCandidate>& expected = found->second;
  std::unordered_map<std::string, double> expected_by_id;
  expected_by_id.reserve(expected.size() * 2 + 1);
  for (const ReferenceCandidate& candidate : expected) {
    expected_by_id.emplace(candidate.reflection_id, candidate.score);
  }
  std::unordered_set<std::string> observed_ids;
  observed_ids.reserve(outcome.result.candidates.size() * 2 + 1);
  double max_error = 0.0;
  for (const ScoredCandidate& candidate : outcome.result.candidates) {
    observed_ids.insert(candidate.reflection_id);
    const auto expected_it = expected_by_id.find(candidate.reflection_id);
    if (expected_it == expected_by_id.end()) {
      outcome.missing_reflections.push_back(candidate.reflection_id);
    } else {
      max_error = std::max(max_error, std::abs(candidate.score - expected_it->second));
    }
  }
  for (const ReferenceCandidate& candidate : expected) {
    if (observed_ids.find(candidate.reflection_id) == observed_ids.end()) {
      outcome.extra_reflections.push_back(candidate.reflection_id);
    }
  }
  outcome.max_abs_score_error = max_error;
  if (outcome.missing_reflections.empty() && outcome.extra_reflections.empty() &&
      max_error <= 1e-6) {
    outcome.reference_status = "match";
  } else {
    outcome.reference_status = "mismatch";
    outcome.result.decision = "review";
    if (outcome.result.reason.empty()) outcome.result.reason = "reference mismatch";
    else outcome.result.reason += "; reference mismatch";
  }
}

void writeCandidateArray(std::ostream& out, const std::vector<ScoredCandidate>& candidates) {
  out << '[';
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    if (i != 0) out << ',';
    out << "{\"reflection_id\":\"" << diffraction::escapeJsonString(candidates[i].reflection_id)
        << "\",\"score\":" << diffraction::formatDouble(candidates[i].score) << '}';
  }
  out << ']';
}

void writeStringArray(std::ostream& out, const std::vector<std::string>& values) {
  out << '[';
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i != 0) out << ',';
    out << '"' << diffraction::escapeJsonString(values[i]) << '"';
  }
  out << ']';
}

void writeOutcome(std::ostream& out, const Outcome& outcome) {
  const BatchIndexResult& result = outcome.result;
  out << "{\"index_id\":\"" << diffraction::escapeJsonString(result.index_id)
      << "\",\"status\":\"" << result.status << "\",\"decision\":\"" << result.decision
      << "\",\"intensity_length\":" << result.intensity_length
      << ",\"candidate_total\":" << result.candidate_total
      << ",\"top_k\":" << result.requested_top_k << ",\"boundary_flags\":"
      << boundaryJson(result.boundary) << ",\"candidates\":";
  writeCandidateArray(out, result.candidates);
  out << ",\"reference\":{\"status\":\"" << outcome.reference_status
      << "\",\"max_abs_score_error\":" << diffraction::formatDouble(outcome.max_abs_score_error)
      << ",\"ours_not_in_reference\":";
  writeStringArray(out, outcome.missing_reflections);
  out << ",\"reference_not_in_ours\":";
  writeStringArray(out, outcome.extra_reflections);
  out << '}';
  if (!result.reason.empty()) {
    out << ",\"reason\":\"" << diffraction::escapeJsonString(result.reason) << '"';
  }
  out << "}\n";
}

struct SummaryCounts {
  std::size_t total = 0;
  std::size_t usable = 0;
  std::size_t review = 0;
  std::size_t undeterminable = 0;
  std::size_t all_zero = 0;
  std::size_t single_nonzero = 0;
  std::size_t repeated = 0;
  std::size_t invalid = 0;
  std::size_t reference_checked = 0;
  std::size_t reference_matched = 0;
  std::size_t reference_mismatched = 0;
  std::size_t reference_absent = 0;
};

SummaryCounts summarize(const std::vector<Outcome>& outcomes) {
  SummaryCounts counts;
  counts.total = outcomes.size();
  for (const Outcome& outcome : outcomes) {
    if (outcome.result.decision == "usable") ++counts.usable;
    else if (outcome.result.decision == "review") ++counts.review;
    else ++counts.undeterminable;
    if (outcome.result.boundary.all_zero) ++counts.all_zero;
    if (outcome.result.boundary.single_nonzero) ++counts.single_nonzero;
    if (outcome.result.boundary.repeated_intensity) ++counts.repeated;
    if (outcome.result.decision == "undeterminable") ++counts.invalid;
    if (outcome.reference_status == "match") {
      ++counts.reference_checked;
      ++counts.reference_matched;
    } else if (outcome.reference_status == "mismatch") {
      ++counts.reference_checked;
      ++counts.reference_mismatched;
    } else if (outcome.reference_status == "absent") {
      ++counts.reference_absent;
    }
  }
  return counts;
}

void writeSummary(std::ostream& out, const SummaryCounts& counts, double elapsed_ms,
                  long peak_rss_kib, bool reference_provided, std::size_t default_top_k,
                  unsigned threads) {
  out << "{\"total_indices\":" << counts.total
      << ",\"usable_indices\":" << counts.usable
      << ",\"review_indices\":" << counts.review
      << ",\"undeterminable_indices\":" << counts.undeterminable
      << ",\"counts_consistent\":"
      << ((counts.usable + counts.review + counts.undeterminable == counts.total) ? "true"
                                                                                  : "false")
      << ",\"boundary_all_zero_indices\":" << counts.all_zero
      << ",\"boundary_single_nonzero_indices\":" << counts.single_nonzero
      << ",\"boundary_repeated_intensity_indices\":" << counts.repeated
      << ",\"invalid_indices\":" << counts.invalid
      << ",\"reference_provided\":" << (reference_provided ? "true" : "false")
      << ",\"reference_checked\":" << counts.reference_checked
      << ",\"reference_matched\":" << counts.reference_matched
      << ",\"reference_mismatched\":" << counts.reference_mismatched
      << ",\"reference_absent\":" << counts.reference_absent
      << ",\"elapsed_ms\":" << diffraction::formatDouble(elapsed_ms)
      << ",\"peak_rss_mib\":" << diffraction::formatDouble(
             peak_rss_kib < 0 ? -1.0 : static_cast<double>(peak_rss_kib) / 1024.0)
      << ",\"default_top_k\":" << default_top_k << ",\"threads\":" << threads << '}';
}

int run(const Options& options) {
  const auto started = std::chrono::steady_clock::now();
  std::string input_path = options.input;
  std::string io_error;
  if (!diffraction::resolveInputPath(input_path, io_error)) {
    std::cerr << io_error << '\n';
    return 1;
  }

  std::string reference_path = options.reference;
  ReferenceMap reference;
  bool reference_provided = false;
  if (!options.no_reference_check) {
    if (reference_path.empty()) {
      diffraction::discoverReferencePath(input_path, reference_path);
    }
    if (!reference_path.empty()) {
      if (!diffraction::loadReferenceFile(reference_path, reference, io_error)) {
        std::cerr << io_error << '\n';
        return 1;
      }
      reference_provided = true;
      if (!options.quiet) {
        std::cerr << "reference: " << reference_path << " (" << reference.size()
                  << " indices)\n";
      }
    }
  }

  unsigned threads = options.threads;
  if (threads == 0) {
    threads = std::min<unsigned>(16, std::max<unsigned>(1, std::thread::hardware_concurrency()));
  }
  ThreadPool pool(threads);

  std::vector<Outcome> outcomes;
  outcomes.reserve(1024);
  std::deque<std::future<BatchIndexResult>> pending;
  const std::size_t pending_limit = std::max<std::size_t>(4, threads * 2);

  auto finish = [&](BatchIndexResult&& result) {
    Outcome outcome;
    outcome.result = std::move(result);
    if (reference_provided) compareReference(outcome, reference);
    outcomes.push_back(std::move(outcome));
  };

  auto drainOne = [&]() {
    finish(pending.front().get());
    pending.pop_front();
  };

  bool read_ok = diffraction::forEachJsonRecord(
      input_path,
      [&](Json&& record, std::size_t ordinal, const std::string& parse_error) {
        if (!parse_error.empty()) {
          BatchIndexResult bad;
          bad.index_id = diffraction::minimalErrorRecordId(ordinal);
          bad.line_number = ordinal;
          bad.status = "invalid_json";
          bad.decision = "undeterminable";
          bad.reason = parse_error;
          finish(std::move(bad));
          return;
        }
        diffraction::ParsedIndex parsed;
        std::string parse_record_error;
        if (!diffraction::parseIndexRecord(record, ordinal, parsed, parse_record_error)) {
          if (parsed.id.empty()) parsed.id = diffraction::minimalErrorRecordId(ordinal);
          finish(diffraction::processIndex(parsed, options.top_k));
          return;
        }
        auto future = pool.submit(
            [index = std::move(parsed), top_k = options.top_k]() mutable {
              return diffraction::processIndex(index, top_k);
            });
        pending.push_back(std::move(future));
        if (pending.size() >= pending_limit) drainOne();
      },
      io_error);
  if (!read_ok) {
    std::cerr << io_error << '\n';
    return 1;
  }
  while (!pending.empty()) drainOne();

  std::sort(outcomes.begin(), outcomes.end(), [](const Outcome& left, const Outcome& right) {
    if (left.result.index_id != right.result.index_id) {
      return left.result.index_id < right.result.index_id;
    }
    return left.result.line_number < right.result.line_number;
  });

  const auto finished = std::chrono::steady_clock::now();
  const double elapsed_ms =
      std::chrono::duration_cast<std::chrono::nanoseconds>(finished - started).count() / 1'000'000.0;
  const long peak_rss = peakRssKib();
  const SummaryCounts counts = summarize(outcomes);

  std::ofstream file;
  std::ostream* out = &std::cout;
  if (!options.output.empty() && options.output != "-") {
    file.open(options.output, std::ios::binary | std::ios::trunc);
    if (!file) {
      std::cerr << "cannot write output file: " << options.output << '\n';
      return 1;
    }
    out = &file;
  }

  *out << "{\"schema\":\"diffraction-filter.result/v1\",\"summary\":";
  writeSummary(*out, counts, elapsed_ms, peak_rss, reference_provided,
               options.top_k == 0 ? 8 : options.top_k, threads);
  *out << ",\"indices\":[\n";
  for (std::size_t i = 0; i < outcomes.size(); ++i) {
    if (i != 0) *out << ",\n";
    writeOutcome(*out, outcomes[i]);
  }
  *out << "\n]}\n";
  if (!*out) {
    std::cerr << "failed while writing output\n";
    return 1;
  }
  if (file) file.close();

  if (!options.quiet) {
    std::cerr << "processed " << counts.total << " indices in " << std::fixed
              << std::setprecision(3) << elapsed_ms << " ms; usable=" << counts.usable
              << " review=" << counts.review << " undeterminable=" << counts.undeterminable
              << " peak_rss=" << std::setprecision(1)
              << (peak_rss < 0 ? -1.0 : static_cast<double>(peak_rss) / 1024.0) << " MiB\n";
  }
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
  if (options.input.empty()) {
    std::cerr << "missing input path\n";
    printUsage(argv[0]);
    return 2;
  }
  return run(options);
}
