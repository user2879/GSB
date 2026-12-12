#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "railrect/output.hpp"
#include "railrect/rectifier.hpp"
#include "railrect/stream_parser.hpp"

namespace {

struct Options {
  std::string input;
  std::string output;
  std::string mode = "chunk:4096";
};

std::size_t parse_size_spec(const std::string& text) {
  std::string value = text;
  std::size_t multiplier = 1;
  if (value.size() >= 3 && value.compare(value.size() - 3, 3, "KiB") == 0) {
    multiplier = 1024;
    value.erase(value.size() - 3);
  } else if (value.size() >= 2 && value.compare(value.size() - 2, 2, "K") == 0) {
    multiplier = 1024;
    value.erase(value.size() - 1);
  } else if (value.size() >= 2 && value.compare(value.size() - 2, 2, "MiB") == 0) {
    multiplier = 1024ULL * 1024;
    value.erase(value.size() - 3);
  }

  std::size_t parsed = 0;
  for (char c : value) {
    if (c < '0' || c > '9') throw std::invalid_argument("invalid size: " + text);
    parsed = parsed * 10 + static_cast<std::size_t>(c - '0');
  }
  if (parsed == 0) throw std::invalid_argument("block size must be positive");
  return parsed * multiplier;
}

std::size_t resolve_mode(const std::string& mode, std::string& canonical) {
  if (mode == "byte" || mode == "bytes:1" || mode == "bytes:1b") {
    canonical = "byte";
    return 1;
  }
  if (mode == "bytes:16" || mode == "16b" || mode == "16B") {
    canonical = "bytes:16";
    return 16;
  }
  if (mode == "chunk:4096" || mode == "bytes:4096" || mode == "4k" || mode == "4K" ||
      mode == "4KiB") {
    canonical = "chunk:4096";
    return 4096;
  }
  if (mode == "burst:256k" || mode == "chunk:262144" || mode == "256k" ||
      mode == "256K" || mode == "256KiB") {
    canonical = "burst:256k";
    return 256U * 1024U;
  }
  if (mode.rfind("bytes:", 0) == 0) {
    std::size_t size = parse_size_spec(mode.substr(6));
    canonical = "bytes:" + std::to_string(size);
    return size;
  }
  if (mode.rfind("chunk:", 0) == 0) {
    std::size_t kib = parse_size_spec(mode.substr(6));
    canonical = "chunk:" + std::to_string(kib) + "KiB";
    return kib * 1024;
  }
  throw std::invalid_argument("unknown arrival mode: " + mode);
}

Options parse_args(int argc, char** argv) {
  Options options;
  std::vector<std::string> positional;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto require_value = [&](const std::string& name) -> std::string {
      if (i + 1 >= argc) throw std::invalid_argument(name + " requires a value");
      return std::string(argv[++i]);
    };
    if (arg == "-h" || arg == "--help") {
      std::cout << "Usage: rail_rectify <input.reveal> <output_dir> [mode]\n"
                   "Modes: byte | bytes:16 | chunk:4096 | burst:256k | bytes:N | chunk:KiB\n";
      std::exit(0);
    } else if (arg == "-i" || arg == "--input") {
      options.input = require_value(arg);
    } else if (arg == "-o" || arg == "--output") {
      options.output = require_value(arg);
    } else if (arg == "-m" || arg == "--mode") {
      options.mode = require_value(arg);
    } else if (arg.rfind("--input=", 0) == 0) {
      options.input = arg.substr(8);
    } else if (arg.rfind("--output=", 0) == 0) {
      options.output = arg.substr(9);
    } else if (arg.rfind("--mode=", 0) == 0) {
      options.mode = arg.substr(7);
    } else {
      positional.push_back(arg);
    }
  }

  if (!options.input.empty() && !options.output.empty()) return options;
  if (positional.size() >= 1 && options.input.empty()) options.input = positional[0];
  if (positional.size() >= 2 && options.output.empty()) options.output = positional[1];
  if (positional.size() >= 3) options.mode = positional[2];
  if (options.input.empty() || options.output.empty()) {
    throw std::invalid_argument("input and output directory are required");
  }
  return options;
}

class BufferedBlockReader {
 public:
  explicit BufferedBlockReader(const std::string& path) : input_(path, std::ios::binary) {
    if (!input_) throw std::runtime_error("cannot open input: " + path);
    io_buffer_.resize(1U << 20);
  }

  std::size_t read_block(std::uint8_t* destination, std::size_t wanted) {
    std::size_t copied = 0;
    while (copied < wanted) {
      if (io_position_ == io_length_) {
        input_.read(reinterpret_cast<char*>(io_buffer_.data()),
                    static_cast<std::streamsize>(io_buffer_.size()));
        io_length_ = static_cast<std::size_t>(input_.gcount());
        io_position_ = 0;
        if (io_length_ == 0) break;
      }
      std::size_t take = std::min(wanted - copied, io_length_ - io_position_);
      std::memcpy(destination + copied, io_buffer_.data() + io_position_, take);
      io_position_ += take;
      copied += take;
    }
    return copied;
  }

 private:
  std::ifstream input_;
  std::vector<char> io_buffer_;
  std::size_t io_position_ = 0;
  std::size_t io_length_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
  try {
    Options options = parse_args(argc, argv);
    std::string canonical_mode;
    const std::size_t block_size = resolve_mode(options.mode, canonical_mode);

    std::filesystem::create_directories(options.output);

    std::vector<railrect::LatencySample> latencies;
    railrect::Rectifier rectifier(&latencies);
    railrect::StreamParser parser([&](railrect::CommandRecord record) {
      rectifier.submit(std::move(record));
    });

    BufferedBlockReader reader(options.input);
    std::vector<std::uint8_t> block(block_size);
    std::uint64_t bytes = 0;

    const auto started = std::chrono::steady_clock::now();
    while (true) {
      std::size_t received = reader.read_block(block.data(), block.size());
      if (received == 0) break;
      parser.feed(block.data(), received);
      bytes += static_cast<std::uint64_t>(received);
    }
    parser.finish();
    const auto finished = std::chrono::steady_clock::now();
    const double rectify_seconds =
        std::chrono::duration<double>(finished - started).count();

    const std::string ledger_path = options.output + "/ledger.jsonl";
    const std::string dispatch_path = options.output + "/dispatch.jsonl";
    const std::string findings_path = options.output + "/findings.jsonl";
    const std::string latencies_path = options.output + "/latencies.jsonl";
    const std::string summary_path = options.output + "/summary.json";
    const std::string dispatch_text_path = options.output + "/dispatch.txt";
    const std::string review_text_path = options.output + "/manual-review.txt";

    railrect::write_command_ledger(ledger_path, rectifier.commands());
    railrect::write_dispatch_jsonl(dispatch_path, rectifier.commands());
    railrect::write_findings_jsonl(findings_path, rectifier.commands());
    railrect::write_latencies_jsonl(latencies_path, latencies);
    railrect::write_dispatch_text(dispatch_text_path, rectifier.commands());
    railrect::write_manual_review_text(review_text_path, rectifier.commands());

    std::vector<std::int64_t> latency_values;
    latency_values.reserve(latencies.size());
    for (const auto& sample : latencies) latency_values.push_back(sample.latency_ns);

    railrect::Metrics metrics;
    metrics.bytes = bytes;
    metrics.rectify_seconds = rectify_seconds;
    metrics.throughput_mib_per_s =
        rectify_seconds > 0.0 ? static_cast<double>(bytes) / 1048576.0 / rectify_seconds : 0.0;
    metrics.peak_rss_kib = railrect::read_peak_rss_kib();
    metrics.latency_count = latency_values.size();
    metrics.p50_ns = railrect::percentile_nearest_rank(latency_values, 0.50);
    metrics.p95_ns = railrect::percentile_nearest_rank(latency_values, 0.95);
    metrics.p99_ns = railrect::percentile_nearest_rank(latency_values, 0.99);
    metrics.max_ns = latency_values.empty() ? 0 : *std::max_element(
        latency_values.begin(), latency_values.end());

    railrect::write_summary_json(summary_path, canonical_mode, rectifier.commands(), metrics);

    std::cout << "mode=" << canonical_mode << " bytes=" << bytes
              << " commands=" << rectifier.commands().size()
              << " throughput_mib_s=" << metrics.throughput_mib_per_s
              << " rss_hwm_kib=" << metrics.peak_rss_kib
              << " p99_ns=" << metrics.p99_ns << " max_ns=" << metrics.max_ns << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "rail_rectify: " << error.what() << '\n';
    return 2;
  }
}
