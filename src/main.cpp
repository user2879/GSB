#include "seedlab/kernel.hpp"
#include "seedlab/metrics.hpp"
#include "seedlab/output.hpp"
#include "seedlab/parser.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct CliOptions {
  std::vector<fs::path> inputs;
  std::vector<fs::path> references;
  fs::path output_dir = "artifacts/seedlab-output";
  seedlab::KernelOptions kernel;
};

void print_usage(std::ostream& out) {
  out << R"(seedlab-kernel — deterministic seed viability estimation kernel

Usage:
  seedlab-kernel [options] [observation_path] [reference_path] [output_dir]

Options:
  -i, --observations <path>   Observation file or directory (repeatable; comma lists allowed)
      --input <path>           Alias for --observations
  -r, --reference <path>      Independent full-review reference file or directory
      --ref <path>            Alias for --reference
  -o, --output-dir <path>     Output directory (default: artifacts/seedlab-output)
      --confidence <0..1>      Interval confidence target (default: 0.95)
      --min-observation-days <n>
      --min-total-samples <n>
      --min-median-sample <n>
      --min-post-shift-days <n>
      --min-post-shift-samples <n>
      --zero-sparse-sample <n>
      --interruption-gap-days <n>
  -h, --help                  Show this help
  -v, --version               Show version

Supported observation schemas include CSV/TSV with Chinese or English headers,
JSON/JSONL rows, and key-value text blocks. Recognized fields include batch id,
observation/day/date, cumulative storage days, germinated count, sampled grain
count and temperature band. Reference files may use batch_id + reference_value
or a JSON batch-id to value mapping; percentages are normalized to fractions.
)";
}

std::string option_value(const std::vector<std::string>& args, std::size_t& index,
                         const std::string& name) {
  const std::string& argument = args[index];
  const std::string prefix = name + "=";
  if (argument.rfind(prefix, 0) == 0) return argument.substr(prefix.size());
  if (index + 1 >= args.size()) throw std::runtime_error("missing value for " + name);
  ++index;
  return args[index];
}

void append_paths(std::vector<fs::path>& destination, const std::string& value) {
  std::string current;
  for (char ch : value) {
    if (ch == ',') {
      if (!current.empty()) destination.emplace_back(current);
      current.clear();
    } else {
      current.push_back(ch);
    }
  }
  if (!current.empty()) destination.emplace_back(current);
}

CliOptions parse_args(int argc, char** argv) {
  std::vector<std::string> args;
  args.reserve(static_cast<std::size_t>(argc));
  for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

  CliOptions cli;
  std::vector<fs::path> positional;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "-h" || arg == "--help") {
      print_usage(std::cout);
      std::exit(0);
    }
    if (arg == "-v" || arg == "--version") {
      std::cout << "seedlab-kernel 1.0.0\n";
      std::exit(0);
    }
    if (arg == "-i" || arg == "--observations" || arg.rfind("--observations=", 0) == 0 ||
        arg == "--input" || arg.rfind("--input=", 0) == 0) {
      const std::string name = arg.rfind("--input", 0) == 0 && arg != "--input"
                                   ? "--input"
                                   : (arg.rfind("--observations", 0) == 0
                                          ? "--observations"
                                          : arg);
      append_paths(cli.inputs, option_value(args, i, name));
    } else if (arg == "-r" || arg == "--reference" || arg.rfind("--reference=", 0) == 0 ||
               arg == "--ref" || arg.rfind("--ref=", 0) == 0) {
      const std::string name = arg.rfind("--ref", 0) == 0 && arg != "--ref" ? "--ref"
                                                                             : "--reference";
      append_paths(cli.references, option_value(args, i, name));
    } else if (arg == "-o" || arg == "--output-dir" || arg.rfind("--output-dir=", 0) == 0 ||
               arg == "--out" || arg.rfind("--out=", 0) == 0) {
      const std::string name = arg.rfind("--out", 0) == 0 && arg != "--out" ? "--out"
                                                                             : "--output-dir";
      cli.output_dir = option_value(args, i, name);
    } else if (arg.rfind("--confidence", 0) == 0) {
      cli.kernel.confidence = std::stod(option_value(args, i, "--confidence"));
    } else if (arg.rfind("--min-observation-days", 0) == 0) {
      cli.kernel.min_observation_days = std::stoi(option_value(args, i, "--min-observation-days"));
    } else if (arg.rfind("--min-total-samples", 0) == 0) {
      cli.kernel.min_total_samples =
          std::stoll(option_value(args, i, "--min-total-samples"));
    } else if (arg.rfind("--min-median-sample", 0) == 0) {
      cli.kernel.min_median_sample =
          std::stoll(option_value(args, i, "--min-median-sample"));
    } else if (arg.rfind("--min-post-shift-days", 0) == 0) {
      cli.kernel.min_post_shift_days =
          std::stoi(option_value(args, i, "--min-post-shift-days"));
    } else if (arg.rfind("--min-post-shift-samples", 0) == 0) {
      cli.kernel.min_post_shift_samples =
          std::stoll(option_value(args, i, "--min-post-shift-samples"));
    } else if (arg.rfind("--zero-sparse-sample", 0) == 0) {
      cli.kernel.zero_sparse_sample =
          std::stoll(option_value(args, i, "--zero-sparse-sample"));
    } else if (arg.rfind("--interruption-gap-days", 0) == 0) {
      cli.kernel.interruption_min_gap_days =
          std::stoi(option_value(args, i, "--interruption-gap-days"));
    } else if (arg.rfind("--", 0) == 0) {
      throw std::runtime_error("unknown option: " + arg);
    } else {
      positional.emplace_back(arg);
    }
  }

  if (!positional.empty()) cli.inputs.push_back(positional[0]);
  if (positional.size() >= 2) cli.references.push_back(positional[1]);
  if (positional.size() >= 3) cli.output_dir = positional[2];
  return cli;
}

std::vector<fs::path> default_input_candidates() {
  std::vector<fs::path> candidates = {"data", "input", "inputs", "samples",
                                       "sample", "observations", "examples/sample", "."};
  std::error_code error;
  fs::path executable = fs::read_symlink("/proc/self/exe", error);
  if (!error) {
    const fs::path bin_dir = executable.parent_path();
    const fs::path project_root = bin_dir.parent_path();
    candidates.push_back(project_root / "data");
    candidates.push_back(project_root / "examples" / "sample");
    candidates.push_back(project_root);
  }
  return candidates;
}

long long peak_rss_kib() {
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) == 0) return usage.ru_maxrss;
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    CliOptions cli = parse_args(argc, argv);

    if (cli.inputs.empty()) {
      for (const fs::path& candidate : default_input_candidates()) {
        std::error_code error;
        if (fs::exists(candidate, error)) {
          cli.inputs.push_back(candidate);
          break;
        }
      }
    }
    if (cli.inputs.empty()) {
      print_usage(std::cerr);
      return 2;
    }

    const auto started = std::chrono::steady_clock::now();
    const seedlab::DiscoveredInputs discovered =
        seedlab::discover_inputs(cli.inputs, cli.references);
    if (discovered.observations.empty()) {
      std::cerr << "seedlab-kernel: no observation files found in: ";
      for (const fs::path& path : cli.inputs) std::cerr << path.string() << ' ';
      std::cerr << '\n';
      print_usage(std::cerr);
      return 2;
    }

    seedlab::LoadedData data =
        seedlab::load_data(discovered.observations, discovered.references);
    if (data.observations.empty()) {
      std::cerr << "seedlab-kernel: observation files were found but no usable rows were parsed\n";
      return 2;
    }

    std::vector<seedlab::BatchResult> results = seedlab::analyze(data, cli.kernel);
    seedlab::EvaluationReport evaluation = seedlab::evaluate_against_references(results);
    const auto finished = std::chrono::steady_clock::now();

    seedlab::RunSummary summary;
    summary.batch_count = static_cast<int>(results.size());
    summary.observation_count = static_cast<int>(data.observations.size());
    summary.reference_count = static_cast<int>(data.references.size());
    summary.elapsed_seconds =
        std::chrono::duration<double>(finished - started).count();
    summary.peak_rss_kib = peak_rss_kib();
    summary.evaluation = evaluation;

    seedlab::OutputPaths paths = seedlab::write_outputs(cli.output_dir, results, summary);

    std::cout << "seedlab-kernel: batches=" << summary.batch_count
              << " observations=" << summary.observation_count
              << " references=" << summary.reference_count << '\n';
    std::cout << "output directory: " << paths.directory.string() << '\n';
    std::cout << "  estimates:      " << paths.estimates.string() << '\n';
    std::cout << "  daily series:   " << paths.daily_series.string() << '\n';
    std::cout << "  resample list:  " << paths.resample_list.string() << '\n';
    std::cout << "  ranking:        " << paths.ranking.string() << '\n';
    std::cout << "  events:         " << paths.events.string() << '\n';
    if (evaluation.compared_batches > 0) {
      std::cout << "reference check: MAE=" << evaluation.mae
                << " coverage=" << evaluation.coverage
                << " Kendall-tau-b=" << evaluation.kendall_tau_b << '\n';
    }
    std::cout << "elapsed=" << summary.elapsed_seconds << "s peak_rss="
              << summary.peak_rss_kib / 1024.0 << " MiB\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "seedlab-kernel: error: " << error.what() << '\n';
    return 1;
  }
}
