#include "mycology/engine.h"
#include "mycology/pipeline.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using mycology::AnalyzeOptions;
using mycology::BatchProcessor;
using mycology::BatchSummary;
using mycology::BatchWriter;
using mycology::ImageInput;
using mycology::Metric;

struct ParsedSize {
  std::size_t value = 0;
};

std::size_t parse_size(std::string_view text, const char* option) {
  if (text.empty()) {
    throw std::invalid_argument(std::string(option) + " requires a size");
  }
  std::size_t multiplier = 1;
  auto strip_suffix = [&](std::string_view suffix, std::size_t factor) {
    if (text.size() >= suffix.size() &&
        text.substr(text.size() - suffix.size()) == suffix) {
      multiplier = factor;
      text.remove_suffix(suffix.size());
      return true;
    }
    return false;
  };
  if (!strip_suffix("KiB", 1024) && !strip_suffix("kiB", 1024) &&
      !strip_suffix("KIB", 1024) && !strip_suffix("MiB", 1024u * 1024u) &&
      !strip_suffix("miB", 1024u * 1024u) && !strip_suffix("MIB", 1024u * 1024u) &&
      !strip_suffix("KB", 1024) && !strip_suffix("kb", 1024) &&
      !strip_suffix("MB", 1024u * 1024u) && !strip_suffix("mb", 1024u * 1024u) &&
      !strip_suffix("K", 1024) && !strip_suffix("k", 1024) &&
      !strip_suffix("M", 1024u * 1024u) && !strip_suffix("m", 1024u * 1024u)) {
    multiplier = 1;
  }
  std::string digits(text);
  char* end = nullptr;
  errno = 0;
  const unsigned long long parsed = std::strtoull(digits.c_str(), &end, 10);
  if (errno != 0 || end == digits.c_str() || *end != '\0') {
    throw std::invalid_argument(std::string("invalid size for ") + option + ": " +
                                std::string(text));
  }
  return static_cast<std::size_t>(parsed) * multiplier;
}

std::uint32_t parse_u32(const std::string& text, const char* option) {
  char* end = nullptr;
  errno = 0;
  const unsigned long value = std::strtoul(text.c_str(), &end, 10);
  if (errno != 0 || end == text.c_str() || *end != '\0' ||
      value > std::numeric_limits<std::uint32_t>::max()) {
    throw std::invalid_argument(std::string("invalid integer for ") + option + ": " + text);
  }
  return static_cast<std::uint32_t>(value);
}

std::uint64_t parse_u64(const std::string& text, const char* option) {
  char* end = nullptr;
  errno = 0;
  const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
  if (errno != 0 || end == text.c_str() || *end != '\0') {
    throw std::invalid_argument(std::string("invalid integer for ") + option + ": " + text);
  }
  return static_cast<std::uint64_t>(value);
}

double parse_double(const std::string& text, const char* option) {
  char* end = nullptr;
  errno = 0;
  const double value = std::strtod(text.c_str(), &end);
  if (errno != 0 || end == text.c_str() || *end != '\0' || !(value >= 0.0) ||
      !(value <= 1.0)) {
    throw std::invalid_argument(std::string("invalid value for ") + option + ": " + text);
  }
  return value;
}

void print_usage() {
  std::cout
      << "myco_batch - streaming mycelium-cap region histogram engine\n\n"
      << "Usage:\n"
      << "  myco_batch analyze INPUT --out DIR [options]\n"
      << "  myco_batch make OUTPUT [options]\n"
      << "  myco_batch inspect INPUT\n\n"
      << "Analyze options:\n"
      << "  --out DIR              output directory (required)\n"
      << "  --chunk-size SIZE      feed boundary, default 4MiB (e.g. 4MiB, 64MiB, 4096)\n"
      << "  --no-jsonl             do not emit regions.jsonl\n"
      << "  --io-mode MODE         read (default, bounded heap buffer) or mmap\n"
      << "  --repeat N             process INPUT N times in this process (default 1)\n"
      << "  --out-base DIR         with repeat, write RUN-0001 .. under DIR\n\n"
      << "Make options:\n"
      << "  --images N             number of normal images, default 20\n"
      << "  --seed N               deterministic seed, default 1\n"
      << "  --side-min N           default 64\n"
      << "  --side-max N           default 512\n"
      << "  --side N               fixed side (overrides min/max)\n"
      << "  --regions N            declared partition count, default 24\n"
      << "  --sheds N              number of shed ids, default 1\n"
      << "  --batches N            number of batch ids, default 1\n"
      << "  --min-samples N        default 16\n"
      << "  --threshold X          recheck threshold in [0,1], default 0.62\n"
      << "  --metric NAME          entropy|spread|collision|variance|range\n"
      << "  --edge-cases           append malformed and boundary records\n\n"
      << "The canonical stream format is documented in docs/FORMAT.md.\n";
}

struct MakeOptions {
  std::string output;
  std::uint64_t images = 20;
  std::uint64_t seed = 1;
  std::uint32_t side_min = 64;
  std::uint32_t side_max = 512;
  std::uint32_t regions = 24;
  std::uint32_t sheds = 1;
  std::uint32_t batches = 1;
  std::uint32_t min_samples = 16;
  std::uint32_t threshold_ppm = 620000;
  Metric metric = Metric::Entropy;
  bool edge_cases = false;
};

std::uint64_t splitmix64(std::uint64_t& state) noexcept {
  std::uint64_t z = (state += 0x9e3779b97f4a7c15ull);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
  return z ^ (z >> 31);
}

std::uint8_t random_byte(std::uint64_t& state) noexcept {
  return static_cast<std::uint8_t>(splitmix64(state) >> 56);
}

std::string make_id(const char* prefix, std::uint64_t value, int width) {
  std::ostringstream out;
  out << prefix << std::setw(width) << std::setfill('0') << value;
  return out.str();
}

void add_edge_cases(BatchWriter& writer, const MakeOptions& options,
                    std::uint64_t& sequence) {
  const std::string shed = "SHED-EDGE";
  const std::string batch = "BATCH-EDGE";
  const std::uint32_t side = 64;
  mycology::Policy policy;
  policy.region_count = options.regions == 0 ? 4 : options.regions;
  policy.min_samples = options.min_samples;
  policy.threshold_ppm = options.threshold_ppm;
  policy.metric = options.metric;

  auto emit = [&](std::string image_id, std::vector<std::uint8_t> gray,
                  std::vector<std::uint8_t> mask) {
    ImageInput input;
    input.shed_id = shed;
    input.batch_id = batch;
    input.image_id = image_id;
    input.width = side;
    input.height = side;
    input.policy = policy;
    input.gray = std::string_view(reinterpret_cast<const char*>(gray.data()), gray.size());
    input.mask = std::string_view(reinterpret_cast<const char*>(mask.data()), mask.size());
    input.sequence = sequence++;
    writer.append(input);
  };

  if (policy.region_count < 4) {
    policy.region_count = 4;
  }

  emit(make_id("EDGE-BACKGROUND-", sequence, 4), std::vector<std::uint8_t>(side * side, 0),
       std::vector<std::uint8_t>(side * side, 0));
  emit(make_id("EDGE-FLAT-", sequence, 4), std::vector<std::uint8_t>(side * side, 77),
       std::vector<std::uint8_t>(side * side, 1));

  std::vector<std::uint8_t> single_gray(side * side, 0);
  std::vector<std::uint8_t> single_mask(side * side, 0);
  single_gray[side * side / 2] = 212;
  single_mask[side * side / 2] = 2;
  emit(make_id("EDGE-SINGLE-PIXEL-", sequence, 4), std::move(single_gray),
       std::move(single_mask));

  std::vector<std::uint8_t> low_mask(side * side, 0);
  for (std::size_t i = 0; i < low_mask.size() / 2; ++i) low_mask[i] = 1;
  low_mask[0] = 3;
  low_mask[1] = 3;
  std::vector<std::uint8_t> low_gray(side * side, 0);
  for (std::size_t i = 0; i < low_gray.size(); ++i) low_gray[i] = static_cast<std::uint8_t>(i);
  emit(make_id("EDGE-LOW-COUNT-", sequence, 4), std::move(low_gray), std::move(low_mask));

  std::vector<std::uint8_t> out_mask(side * side, 1);
  out_mask[0] = 9;
  out_mask[1] = 9;
  out_mask[2] = 17;
  emit(make_id("EDGE-OUT-OF-RANGE-", sequence, 4),
       std::vector<std::uint8_t>(side * side, 91), std::move(out_mask));

  // Two malformed framing-valid records. Their declared width/height is 64x64
  // while their payload lengths are deliberately wrong; the analyzer must emit
  // length_mismatch rather than silently reading past either array.
  emit(make_id("EDGE-GRAY-LENGTH-", sequence, 4),
       std::vector<std::uint8_t>(side * side - 1, 23),
       std::vector<std::uint8_t>(side * side, 1));
  emit(make_id("EDGE-MASK-LENGTH-", sequence, 4),
       std::vector<std::uint8_t>(side * side, 23),
       std::vector<std::uint8_t>(side * side - 1, 1));

  // One record with 199 distinct out-of-range region ids. The output detail
  // list must remain fixed-size while the summary still counts every record.
  std::vector<std::uint8_t> many_gray(200, 55);
  std::vector<std::uint8_t> many_mask(200);
  for (std::size_t i = 0; i < many_mask.size(); ++i) {
    many_mask[i] = static_cast<std::uint8_t>(i + 1);
  }
  ImageInput many;
  const std::string many_id = make_id("EDGE-MANY-INVALID-", sequence, 4);
  many.shed_id = shed;
  many.batch_id = batch;
  many.image_id = many_id;
  many.width = 200;
  many.height = 1;
  many.policy = policy;
  many.policy.region_count = 1;
  many.policy.min_samples = 1;
  many.gray = std::string_view(reinterpret_cast<const char*>(many_gray.data()),
                               many_gray.size());
  many.mask = std::string_view(reinterpret_cast<const char*>(many_mask.data()),
                               many_mask.size());
  many.sequence = sequence++;
  writer.append(many);
}

int command_analyze(int argc, char** argv) {
  std::vector<std::string> inputs;
  std::string output_base;
  std::size_t chunk_size = mycology::kDefaultChunkBytes;
  bool no_jsonl = false;
  bool use_mmap = false;
  bool use_read = false;
  std::uint32_t repeat = 1;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    auto need = [&](const char* name) -> std::string {
      if (i + 1 >= argc) throw std::invalid_argument(std::string(name) + " needs a value");
      return argv[++i];
    };
    if (arg == "--out" || arg == "--out-base") {
      output_base = need(arg.c_str());
    } else if (arg == "--chunk-size") {
      chunk_size = parse_size(need("--chunk-size"), "--chunk-size");
    } else if (arg == "--no-jsonl") {
      no_jsonl = true;
    } else if (arg == "--io-mode") {
      const std::string mode = need("--io-mode");
      if (mode == "read") {
        use_mmap = false;
        use_read = true;
      } else if (mode == "mmap") {
        use_mmap = true;
        use_read = false;
      } else {
        throw std::invalid_argument("--io-mode must be read or mmap");
      }
    } else if (arg == "--repeat") {
      repeat = parse_u32(need("--repeat"), "--repeat");
      if (repeat == 0) throw std::invalid_argument("--repeat must be positive");
    } else if (arg == "--help" || arg == "-h") {
      print_usage();
      return 0;
    } else if (!arg.empty() && arg[0] == '-') {
      throw std::invalid_argument("unknown analyze option: " + arg);
    } else {
      inputs.push_back(arg);
    }
  }
  if (inputs.empty()) throw std::invalid_argument("analyze requires an input batch");
  if (output_base.empty()) {
    output_base = inputs.front() + ".myco-out";
  }
  if (repeat > 1 && inputs.size() != 1) {
    throw std::invalid_argument("--repeat accepts exactly one input batch");
  }

  int result = 0;
  BatchProcessor processor;
  const std::uint64_t baseline_peak = mycology::peak_rss_kib();
  const std::uint32_t runs =
      repeat > 1 ? repeat : static_cast<std::uint32_t>(inputs.size());
  for (std::uint32_t run = 0; run < runs; ++run) {
    const std::string& input = inputs[run % inputs.size()];
    AnalyzeOptions options;
    options.input_label = input;
    options.chunk_bytes = chunk_size;
    options.write_distributions_jsonl = !no_jsonl;
    options.use_mmap = use_mmap;
    options.use_read = use_read;
    if (repeat == 1 && inputs.size() == 1) {
      options.output_dir = output_base;
    } else {
      std::ostringstream dir;
      dir << output_base << "/RUN-" << std::setw(4) << std::setfill('0') << (run + 1);
      options.output_dir = dir.str();
    }
    const BatchSummary summary = processor.process_file(input, options);
    std::cout << "MYCO_BATCH " << (summary.ok ? "ok" : "error")
              << " input=" << input
              << " images=" << summary.image_records
              << " partitions=" << summary.partition_records_total
              << " judgeable=" << summary.partitions_judgeable
              << " insufficient=" << summary.partitions_insufficient
              << " out_of_range=" << summary.partitions_out_of_range
              << " recheck=" << summary.recheck_true
              << " invalid=" << summary.invalid_records_total
              << " batch_ms=" << std::fixed << std::setprecision(3) << summary.elapsed_ms
              << " peak_rss_mib=" << ((summary.peak_rss_kib + 1023) / 1024)
              << " chunk_bytes=" << summary.chunk_bytes
              << " dist_hash=0x" << std::hex << summary.distribution_hash << std::dec;
    if (!summary.ok) {
      std::cout << " error=\"" << summary.error << "\"";
      result = 2;
    }
    std::cout << "\n";
    const std::uint64_t peak = mycology::peak_rss_kib();
    if (run != 0 && peak > baseline_peak + 4096) {
      // This is diagnostic only, not a failure: VmHWM is a process lifetime
      // high-water mark and therefore can never decrease.
      std::cerr << "note: process lifetime peak RSS is " << (peak / 1024)
                << " MiB after run " << (run + 1) << "\n";
    }
  }
  return result;
}

int command_make(int argc, char** argv) {
  MakeOptions options;
  if (argc < 3) throw std::invalid_argument("make requires an output path");
  options.output = argv[2];
  for (int i = 3; i < argc; ++i) {
    const std::string arg = argv[i];
    auto need = [&](const char* name) -> std::string {
      if (i + 1 >= argc) throw std::invalid_argument(std::string(name) + " needs a value");
      return argv[++i];
    };
    if (arg == "--images") {
      options.images = parse_u64(need("--images"), "--images");
    } else if (arg == "--seed") {
      options.seed = parse_u64(need("--seed"), "--seed");
    } else if (arg == "--side-min") {
      options.side_min = parse_u32(need("--side-min"), "--side-min");
    } else if (arg == "--side-max") {
      options.side_max = parse_u32(need("--side-max"), "--side-max");
    } else if (arg == "--side") {
      options.side_min = options.side_max = parse_u32(need("--side"), "--side");
    } else if (arg == "--regions") {
      options.regions = parse_u32(need("--regions"), "--regions");
    } else if (arg == "--sheds") {
      options.sheds = parse_u32(need("--sheds"), "--sheds");
    } else if (arg == "--batches") {
      options.batches = parse_u32(need("--batches"), "--batches");
    } else if (arg == "--min-samples") {
      options.min_samples = parse_u32(need("--min-samples"), "--min-samples");
    } else if (arg == "--threshold") {
      options.threshold_ppm =
          static_cast<std::uint32_t>(parse_double(need("--threshold"), "--threshold") *
                                     1000000.0 + 0.5);
    } else if (arg == "--metric") {
      if (!mycology::parse_metric(need("--metric"), options.metric)) {
        throw std::invalid_argument("unknown metric");
      }
    } else if (arg == "--edge-cases") {
      options.edge_cases = true;
    } else if (arg == "--help" || arg == "-h") {
      print_usage();
      return 0;
    } else {
      throw std::invalid_argument("unknown make option: " + arg);
    }
  }
  if (options.side_min == 0 || options.side_max < options.side_min || options.side_max > 65535) {
    throw std::invalid_argument("invalid side range");
  }
  if (options.regions > 255) {
    throw std::invalid_argument("--regions must be <= 255 because mask entries are bytes");
  }
  if (options.sheds == 0 || options.batches == 0) {
    throw std::invalid_argument("--sheds and --batches must be positive");
  }

  const std::uint64_t total_records = options.images + (options.edge_cases ? 8 : 0);
  BatchWriter writer(options.output, total_records);
  std::uint64_t rng = options.seed;
  std::uint64_t sequence = 0;
  const std::uint32_t side_span = options.side_max - options.side_min + 1;
  std::vector<std::uint8_t> gray;
  std::vector<std::uint8_t> mask;

  for (std::uint64_t image_index = 0; image_index < options.images; ++image_index) {
    const std::uint32_t width =
        options.side_min + (side_span == 1 ? 0 : static_cast<std::uint32_t>(splitmix64(rng) % side_span));
    const std::uint32_t height =
        options.side_min + (side_span == 1 ? 0 : static_cast<std::uint32_t>(splitmix64(rng) % side_span));
    const std::size_t pixels = static_cast<std::size_t>(width) * height;
    gray.resize(pixels);
    mask.resize(pixels);
    for (std::uint32_t y = 0; y < height; ++y) {
      for (std::uint32_t x = 0; x < width; ++x) {
        const std::size_t index = static_cast<std::size_t>(y) * width + x;
        std::uint32_t region = 1;
        if (options.regions != 0) {
          const std::uint64_t tile =
              static_cast<std::uint64_t>(x >> 3) + static_cast<std::uint64_t>(y >> 3) * 3ull +
              (static_cast<std::uint64_t>(x >> 4) * static_cast<std::uint64_t>(y >> 4));
          region = 1 + static_cast<std::uint32_t>(tile % options.regions);
        }
        mask[index] = static_cast<std::uint8_t>(region);
        switch (region % 4u) {
          case 0:  // flat
            gray[index] = static_cast<std::uint8_t>(32 + region);
            break;
          case 1:  // broad texture: maximum entropy
            gray[index] = random_byte(rng);
            break;
          case 2:  // concentrated but non-degenerate
            gray[index] = static_cast<std::uint8_t>(118 + (splitmix64(rng) % 41));
            break;
          default:  // bimodal edge texture
            gray[index] = static_cast<std::uint8_t>(
                (splitmix64(rng) & 1ull) ? 36u + (region & 7u) : 216u - (region & 7u));
            break;
        }
      }
    }
    const std::string shed = make_id("SHED-", image_index % options.sheds, 3);
    const std::string batch = make_id("BATCH-", image_index % options.batches, 3);
    const std::string image = make_id("IMG-", image_index, 6);
    ImageInput input;
    input.shed_id = shed;
    input.batch_id = batch;
    input.image_id = image;
    input.width = width;
    input.height = height;
    input.policy.region_count = options.regions;
    input.policy.min_samples = options.min_samples;
    input.policy.threshold_ppm = options.threshold_ppm;
    input.policy.metric = options.metric;
    input.gray = std::string_view(reinterpret_cast<const char*>(gray.data()), gray.size());
    input.mask = std::string_view(reinterpret_cast<const char*>(mask.data()), mask.size());
    input.sequence = sequence++;
    writer.append(input);
  }
  if (options.edge_cases) {
    add_edge_cases(writer, options, sequence);
  }
  writer.close();
  std::cout << "MADE " << options.output << " records=" << total_records
            << " images=" << options.images << " side=[" << options.side_min << ","
            << options.side_max << "] regions=" << options.regions
            << " seed=" << options.seed << "\n";
  return 0;
}

int command_inspect(int argc, char** argv) {
  if (argc < 3) throw std::invalid_argument("inspect requires an input batch");
  const std::string input = argv[2];
  std::FILE* file = std::fopen(input.c_str(), "rb");
  if (file == nullptr) throw std::runtime_error("cannot open " + input);
  std::array<std::uint8_t, mycology::kBatchFileHeaderBytes> header{};
  const std::size_t read_size = std::fread(header.data(), 1, header.size(), file);
  std::fclose(file);
  if (read_size != header.size()) throw std::runtime_error("truncated file header");
  if (std::memcmp(header.data(), "MYCOBAT1", 8) != 0) {
    throw std::runtime_error("not a MYCOBATCH/1 stream");
  }
  auto load_u32 = [](const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
  };
  auto load_u64 = [](const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    return v;
  };
  std::cout << "MYCOBATCH version=" << load_u32(header.data() + 8)
            << " header_bytes=" << load_u32(header.data() + 12)
            << " flags=" << load_u64(header.data() + 16)
            << " declared_records=" << load_u64(header.data() + 24) << "\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc < 2) {
      print_usage();
      return 1;
    }
    const std::string command = argv[1];
    if (command == "analyze") return command_analyze(argc, argv);
    if (command == "make") return command_make(argc, argv);
    if (command == "inspect") return command_inspect(argc, argv);
    if (command == "--help" || command == "-h" || command == "help") {
      print_usage();
      return 0;
    }
    throw std::invalid_argument("unknown command: " + command);
  } catch (const std::exception& error) {
    std::cerr << "myco_batch: " << error.what() << "\n";
    return 2;
  }
}
