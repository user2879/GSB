#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "stageflow/output.hpp"
#include "stageflow/rectifier.hpp"

namespace {

using stageflow::Rectifier;
using stageflow::RunSummary;

struct IngestResult {
  RunSummary summary;
  double output_seconds = 0.0;
};

std::string usage() {
  return R"(stageflow - packetized flight-stage telemetry rectifier

Usage:
  stageflow ingest --input FILE --out-dir DIR [--arrival MODE]
  stageflow query  --input FILE --stage-id ID [--arrival MODE]

Arrival modes:
  byte               feed one byte at a time
  32                 32-byte bursts
  256k               256 KiB bursts (default)
  bytes:N            arbitrary N-byte bursts
  chunk:K            K KiB chunks

Ingest writes records.jsonl, timeline.jsonl, findings.jsonl and summary.json.
Query prints the current state of exactly one stage, or found=false.
)";
}

size_t parseArrival(const std::string& mode) {
  if (mode == "byte" || mode == "1" || mode == "bytes:1") {
    return 1;
  }
  if (mode == "32" || mode == "32b" || mode == "bytes:32") {
    return 32;
  }
  if (mode == "256k" || mode == "burst:256k" || mode == "chunk:256") {
    return 256u * 1024u;
  }
  const auto bytes = mode.find("bytes:");
  if (bytes == 0) {
    return static_cast<size_t>(std::stoull(mode.substr(6)));
  }
  const auto chunk = mode.find("chunk:");
  if (chunk == 0) {
    const uint64_t kib = std::stoull(mode.substr(6));
    return static_cast<size_t>(std::max<uint64_t>(1, kib * 1024u));
  }
  throw std::runtime_error("unknown arrival mode: " + mode);
}

std::string valueOf(const std::vector<std::string>& args, size_t* index,
                    const std::string& option) {
  if (*index + 1 >= args.size()) {
    throw std::runtime_error("missing value for " + option);
  }
  ++*index;
  return args[*index];
}

IngestResult ingestFile(const std::string& input, size_t arrival,
                        Rectifier* rectifier) {
  const int fd = ::open(input.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    throw std::runtime_error("cannot open input: " + input);
  }
  struct stat stat_buffer {};
  if (::fstat(fd, &stat_buffer) != 0 || stat_buffer.st_size < 0) {
    ::close(fd);
    throw std::runtime_error("cannot stat input: " + input);
  }
  const uint64_t size = static_cast<uint64_t>(stat_buffer.st_size);
  rectifier->reserveInputBytes(static_cast<size_t>(size));
#ifdef POSIX_FADV_SEQUENTIAL
  (void)::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif

  const size_t buffer_size = std::max<size_t>(256u * 1024u, arrival);
  std::vector<uint8_t> buffer(buffer_size);
  const auto start = std::chrono::steady_clock::now();
  uint64_t consumed = 0;
  while (true) {
    const ssize_t got = ::read(fd, buffer.data(), buffer.size());
    if (got < 0) {
      ::close(fd);
      throw std::runtime_error("read failed: " + input);
    }
    if (got == 0) {
      break;
    }
    const size_t count = static_cast<size_t>(got);
    if (arrival == 1) {
      for (size_t offset = 0; offset < count; ++offset) {
        rectifier->feedByte(buffer[offset]);
      }
    } else {
      for (size_t offset = 0; offset < count; offset += arrival) {
        const size_t take = std::min(arrival, count - offset);
        rectifier->feed(buffer.data() + offset, take);
      }
    }
    consumed += count;
  }
  ::close(fd);
  rectifier->finish();
  const auto end = std::chrono::steady_clock::now();

  IngestResult result;
  result.summary.input_bytes = consumed;
  result.summary.elapsed_seconds =
      std::chrono::duration<double>(end - start).count();
  result.summary.peak_rss_kib = static_cast<size_t>(
      std::stoull(stageflow::peakRssKiB()));
  return result;
}

std::string joinPath(const std::string& directory, const std::string& name) {
  if (directory.empty()) {
    return name;
  }
  if (directory.back() == '/') {
    return directory + name;
  }
  return directory + "/" + name;
}

int ingestCommand(const std::vector<std::string>& args) {
  std::string input;
  std::string out_dir = ".";
  std::string arrival_mode = "256k";
  std::string records;
  std::string timeline;
  std::string findings;
  std::string summary;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--input" || args[i] == "-i") {
      input = valueOf(args, &i, args[i]);
    } else if (args[i] == "--out-dir" || args[i] == "-o") {
      out_dir = valueOf(args, &i, args[i]);
    } else if (args[i] == "--arrival") {
      arrival_mode = valueOf(args, &i, args[i]);
    } else if (args[i] == "--records") {
      records = valueOf(args, &i, args[i]);
    } else if (args[i] == "--timeline") {
      timeline = valueOf(args, &i, args[i]);
    } else if (args[i] == "--findings") {
      findings = valueOf(args, &i, args[i]);
    } else if (args[i] == "--summary") {
      summary = valueOf(args, &i, args[i]);
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << usage();
      return 0;
    } else if (input.empty()) {
      input = args[i];
    } else {
      throw std::runtime_error("unknown argument: " + args[i]);
    }
  }
  if (input.empty()) {
    throw std::runtime_error("ingest requires --input FILE");
  }
  if (records.empty()) {
    records = joinPath(out_dir, "records.jsonl");
  }
  if (timeline.empty()) {
    timeline = joinPath(out_dir, "timeline.jsonl");
  }
  if (findings.empty()) {
    findings = joinPath(out_dir, "findings.jsonl");
  }
  if (summary.empty()) {
    summary = joinPath(out_dir, "summary.json");
  }

  const size_t arrival = parseArrival(arrival_mode);
  Rectifier rectifier;
  IngestResult result = ingestFile(input, arrival, &rectifier);
  result.summary.arrival_mode = arrival_mode;

  const auto output_start = std::chrono::steady_clock::now();
  stageflow::writeRecords(records, rectifier);
  stageflow::writeTimeline(timeline, rectifier);
  stageflow::writeFindings(findings, rectifier);
  stageflow::writeSummary(summary, rectifier, result.summary);
  const auto output_end = std::chrono::steady_clock::now();
  result.output_seconds =
      std::chrono::duration<double>(output_end - output_start).count();

  const double mib = static_cast<double>(result.summary.input_bytes) /
                     (1024.0 * 1024.0);
  const double throughput = result.summary.elapsed_seconds > 0.0
                                ? mib / result.summary.elapsed_seconds
                                : 0.0;
  std::cout << "stages=" << rectifier.orderedRecords().size()
            << " findings=" << rectifier.findings().size()
            << " bytes=" << result.summary.input_bytes
            << " rectify_s=" << result.summary.elapsed_seconds
            << " throughput_mib_s=" << throughput
            << " peak_rss_kib=" << result.summary.peak_rss_kib
            << " output_s=" << result.output_seconds << '\n';
  return 0;
}

int queryCommand(const std::vector<std::string>& args) {
  std::string input;
  std::string arrival_mode = "256k";
  uint64_t stage_id = 0;
  bool saw_id = false;
  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--input" || args[i] == "-i") {
      input = valueOf(args, &i, args[i]);
    } else if (args[i] == "--arrival") {
      arrival_mode = valueOf(args, &i, args[i]);
    } else if (args[i] == "--stage-id") {
      stage_id = std::stoull(valueOf(args, &i, args[i]));
      saw_id = true;
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << usage();
      return 0;
    } else if (input.empty()) {
      input = args[i];
    } else {
      throw std::runtime_error("unknown argument: " + args[i]);
    }
  }
  if (input.empty() || !saw_id) {
    throw std::runtime_error("query requires --input FILE --stage-id ID");
  }
  const size_t arrival = parseArrival(arrival_mode);
  Rectifier rectifier;
  (void)ingestFile(input, arrival, &rectifier);
  stageflow::writeQuery(std::cout, rectifier.query(stage_id));
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    std::vector<std::string> args;
    args.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
      args.emplace_back(argv[i]);
    }
    if (args.size() < 2) {
      std::cout << usage();
      return 64;
    }
    if (args[1] == "ingest" || args[1] == "rectify") {
      return ingestCommand(args);
    }
    if (args[1] == "query") {
      return queryCommand(args);
    }
    if (args[1] == "--help" || args[1] == "-h" || args[1] == "help") {
      std::cout << usage();
      return 0;
    }
    std::cerr << "unknown command: " << args[1] << '\n' << usage();
    return 64;
  } catch (const std::exception& error) {
    std::cerr << "stageflow: " << error.what() << '\n';
    return 2;
  }
}
