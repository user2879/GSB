#include <cstdlib>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "bridge/config.hpp"
#include "bridge/engine.hpp"
#include "bridge/error.hpp"
#include "bridge/grid.hpp"
#include "bridge/table.hpp"

namespace {

struct CliOptions {
  std::string grid;
  std::string queries;
  std::string reference;
  std::string config;
  std::string output_dir = "out";
  bool default_scope = false;
  bool strict_accuracy = true;
  bool quiet = false;
  std::map<std::string, std::string> overrides;
};

void print_usage(std::ostream& out) {
  out << "bridge-kernel: 3D working-condition grid batch conversion kernel\n\n"
      << "Usage:\n"
      << "  bridge-kernel --grid GRID --queries QUERIES [--reference REFERENCE]\n"
      << "                [--config CONFIG] --output-dir OUT [options]\n\n"
      << "Required:\n"
      << "  --grid PATH          Grid CSV (long rows) or JSON file\n"
      << "  --queries PATH       Query CSV file or directory of batch CSV files\n\n"
      << "Reference / reporting:\n"
      << "  --reference PATH     Per-point high-precision coefficient file or dir\n"
      << "                       (query CSV may instead include a reference column)\n"
      << "  --output-dir DIR     Output directory (default: out)\n"
      << "  --overlimit-cap N    Per-batch over-limit records retained (default: 4096)\n"
      << "  --tight X            Tight absolute-error threshold (default: 1e-6)\n"
      << "  --loose X            Hard absolute-error threshold (default: 1e-3)\n"
      << "  --tight-ratio X      Required fraction within tight threshold (default: .999)\n"
      << "\nScope / acceptance:\n"
      << "  --config PATH        Business scope and resource configuration (JSON/key=value)\n"
      << "  --default-scope      Enforce the scope stated in the task statement\n"
      << "  --p95-ms X           P95 latency target used in summary (default: 180)\n"
      << "  --rss-mib X          Tier-A peak RSS target used in summary (default: 200)\n"
      << "  --no-strict-accuracy Do not return E_ACCURACY when reference checks fail\n"
      << "  --quiet              Suppress the human-readable summary\n\n"
      << "Supported canonical grid CSV: temperature,traffic,age,coefficient\n"
      << "Supported canonical query CSV: batch,point_index,temperature,traffic,age\n"
      << "Supported canonical reference CSV: batch,point_index,reference\n";
}

bool take_value(int argc, char** argv, int& i, std::string& target,
                const char* option) {
  if (i + 1 >= argc) {
    throw bridge::AppError(bridge::ErrorCode::Usage,
                           std::string(option) + " requires a value");
  }
  target = argv[++i];
  return true;
}

double parse_double_arg(const std::string& text, const char* option) {
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (end == nullptr || *end != '\0' || !std::isfinite(value)) {
    throw bridge::AppError(bridge::ErrorCode::Usage,
                           std::string(option) + " requires a finite number");
  }
  return value;
}

std::size_t parse_size_arg(const std::string& text, const char* option) {
  char* end = nullptr;
  const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
  if (end == nullptr || *end != '\0') {
    throw bridge::AppError(bridge::ErrorCode::Usage,
                           std::string(option) + " requires a nonnegative integer");
  }
  return static_cast<std::size_t>(value);
}

CliOptions parse_args(int argc, char** argv) {
  CliOptions options;
  std::vector<std::string> positional;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--help" || argument == "-h") {
      print_usage(std::cout);
      std::exit(0);
    } else if (argument == "--grid") {
      take_value(argc, argv, i, options.grid, "--grid");
    } else if (argument == "--queries" || argument == "--query" ||
               argument == "--batches") {
      take_value(argc, argv, i, options.queries, "--queries");
    } else if (argument == "--reference" || argument == "--ref" ||
               argument == "--expected") {
      take_value(argc, argv, i, options.reference, "--reference");
    } else if (argument == "--config") {
      take_value(argc, argv, i, options.config, "--config");
    } else if (argument == "--output-dir" || argument == "--out") {
      take_value(argc, argv, i, options.output_dir, "--output-dir");
    } else if (argument == "--default-scope") {
      options.default_scope = true;
    } else if (argument == "--no-strict-accuracy") {
      options.strict_accuracy = false;
    } else if (argument == "--quiet") {
      options.quiet = true;
    } else if (argument == "--overlimit-cap") {
      std::string value;
      take_value(argc, argv, i, value, "--overlimit-cap");
      options.overrides[argument] = value;
    } else if (argument == "--tight" || argument == "--loose" ||
               argument == "--tight-ratio" || argument == "--p95-ms" ||
               argument == "--rss-mib" || argument == "--threads") {
      std::string value;
      take_value(argc, argv, i, value, argument.c_str());
      options.overrides[argument] = value;
    } else if (argument.rfind("--", 0) == 0 &&
               argument.find('=') != std::string::npos) {
      const std::size_t equals = argument.find('=');
      const std::string key = argument.substr(0, equals);
      const std::string value = argument.substr(equals + 1);
      if (key == "--grid") {
        options.grid = value;
      } else if (key == "--queries" || key == "--query" ||
                 key == "--batches") {
        options.queries = value;
      } else if (key == "--reference" || key == "--ref" ||
                 key == "--expected") {
        options.reference = value;
      } else if (key == "--config") {
        options.config = value;
      } else if (key == "--output-dir" || key == "--out") {
        options.output_dir = value;
      } else {
        options.overrides[key] = value;
      }
    } else if (argument.rfind("--", 0) == 0) {
      throw bridge::AppError(bridge::ErrorCode::Usage,
                             "unknown option: " + argument);
    } else {
      positional.push_back(argument);
    }
  }

  std::vector<std::string> plain;
  for (const std::string& value : positional) {
    if (value.rfind("--", 0) != 0) {
      plain.push_back(value);
    }
  }
  if (options.grid.empty() && plain.size() >= 1) {
    options.grid = plain[0];
  }
  if (options.queries.empty() && plain.size() >= 2) {
    options.queries = plain[1];
  }
  if (options.reference.empty() && plain.size() >= 3) {
    options.reference = plain[2];
  }
  if (options.config.empty() && plain.size() >= 4) {
    options.config = plain[3];
  }
  if (plain.size() >= 5) {
    options.output_dir = plain[4];
  }
  if (options.grid.empty() || options.queries.empty()) {
    throw bridge::AppError(bridge::ErrorCode::Usage,
                           "both --grid and --queries are required");
  }

  return options;
}

void apply_overrides(const CliOptions& options, bridge::ScopeConfig& config) {
  const auto& values = options.overrides;
  const auto read_double = [&](const char* key, double& target) {
    const auto it = values.find(key);
    if (it != values.end()) {
      target = parse_double_arg(it->second, key);
    }
  };
  const auto read_size = [&](const char* key, std::size_t& target) {
    const auto it = values.find(key);
    if (it != values.end()) {
      target = parse_size_arg(it->second, key);
    }
  };
  read_size("--overlimit-cap", config.overlimit_cap);
  read_size("--threads", config.worker_threads);
  read_double("--tight", config.error_policy.tight);
  read_double("--loose", config.error_policy.loose);
  read_double("--tight-ratio", config.error_policy.tight_ratio);
  read_double("--p95-ms", config.p95_limit_ms);
  read_double("--rss-mib", config.rss_tier_a_mib);
}

void print_summary(const bridge::RunResult& run, const bridge::ScopeConfig& config,
                   bool reference_evaluated) {
  std::cout << "status=" << (run.pass ? "PASS" : "FAIL")
            << " batches=" << run.batches.size()
            << " points=" << run.total_points
            << " compared=" << run.total_compared
            << " p95_ms=" << run.p95_ms
            << " max_ms=" << run.max_batch_ms
            << " peak_rss_mib=" << run.peak_rss_mib
            << " working_increment_mib=" << run.working_increment_mib
            << " overlimit_total=" << run.total_overlimit
            << " out_of_range=" << run.total_out_of_range;
  if (reference_evaluated) {
    const double tight_ratio =
        run.total_compared == 0
            ? 0.0
            : static_cast<double>(run.total_within_tight) /
                  static_cast<double>(run.total_compared);
    std::cout << " within_1e-6=" << tight_ratio
              << " within_1e-3="
              << (run.total_compared == 0
                      ? 0.0
                      : static_cast<double>(run.total_within_loose) /
                            static_cast<double>(run.total_compared));
  }
  std::cout << " latency_pass=" << (run.latency_pass ? "true" : "false")
            << " tier_a_pass=" << (run.tier_a_pass ? "true" : "false")
            << " tier_b_pass=" << (run.tier_b_pass ? "true" : "false")
            << "\nsummary=" << run.summary_path << "\n";
  (void)config;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const CliOptions options = parse_args(argc, argv);
    bridge::Grid grid = bridge::Grid::load(options.grid);
    bridge::ScopeConfig config;
    if (options.default_scope) {
      config = bridge::ScopeConfig::defaults();
    }
    if (!options.config.empty()) {
      config = bridge::ScopeConfig::load(options.config);
    }
    apply_overrides(options, config);

    bridge::TableSpec queries =
        bridge::TableSpec::scan(options.queries, bridge::TableRole::Query);
    config.validate_grid(grid);
    config.validate_batches(queries);

    std::unique_ptr<bridge::TableSpec> references;
    if (!options.reference.empty()) {
      references = std::make_unique<bridge::TableSpec>(
          bridge::TableSpec::scan(options.reference,
                                  bridge::TableRole::Reference));
    }

    bridge::EngineOptions engine_options;
    engine_options.grid = &grid;
    engine_options.queries = &queries;
    engine_options.references = references.get();
    engine_options.config = config;
    engine_options.output_dir = options.output_dir;
    const bridge::RunResult run = bridge::run_engine(engine_options);

    if (!options.quiet) {
      print_summary(run, config, run.reference_evaluated);
    }
    if (options.strict_accuracy && run.reference_evaluated && !run.accuracy_pass) {
      std::cerr << "E_ACCURACY reference comparison failed; inspect "
                << run.summary_path << " and " << run.overlimits_path << "\n";
      return static_cast<int>(bridge::ErrorCode::Accuracy);
    }
    return 0;
  } catch (const bridge::AppError& error) {
    std::cerr << bridge::error_name(error.code()) << ": " << error.what()
              << "\n";
    return static_cast<int>(error.code());
  } catch (const std::exception& error) {
    std::cerr << "E_INTERNAL: " << error.what() << "\n";
    return static_cast<int>(bridge::ErrorCode::Internal);
  }
}
