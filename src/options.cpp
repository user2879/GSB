#include "options.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace gsb {
namespace {

bool exists(const std::string& path) {
  std::error_code ec;
  return std::filesystem::is_regular_file(path, ec);
}

std::string findFirst(const std::vector<std::string>& candidates) {
  for (const auto& candidate : candidates) {
    if (exists(candidate)) return candidate;
  }
  return {};
}

std::string findMatching(const std::vector<std::string>& required_fragments,
                         const std::vector<std::string>& excluded_fragments,
                         const std::vector<std::string>& extensions) {
  std::error_code ec;
  std::vector<std::string> matches;
  for (const auto& entry : std::filesystem::directory_iterator(
           std::filesystem::current_path(), ec)) {
    if (ec || !entry.is_regular_file()) continue;
    const std::string name = entry.path().filename().string();
    std::string lower = name;
    for (char& ch : lower) {
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    bool extension_ok = false;
    for (const auto& extension : extensions) {
      if (lower.size() >= extension.size() &&
          lower.compare(lower.size() - extension.size(), extension.size(),
                        extension) == 0) {
        extension_ok = true;
        break;
      }
    }
    if (!extension_ok) continue;
    bool excluded = false;
    for (const auto& fragment : excluded_fragments) {
      if (lower.find(fragment) != std::string::npos) {
        excluded = true;
        break;
      }
    }
    if (excluded) continue;
    bool matched = required_fragments.empty();
    for (const auto& fragment : required_fragments) {
      if (lower.find(fragment) != std::string::npos) {
        matched = true;
        break;
      }
    }
    if (matched) matches.push_back(entry.path().string());
  }
  std::sort(matches.begin(), matches.end());
  return matches.size() == 1 ? matches.front() : std::string{};
}

double parseDouble(const std::string& option, const std::string& value) {
  try {
    std::size_t consumed = 0;
    const double result = std::stod(value, &consumed);
    if (consumed != value.size()) throw std::invalid_argument("trailing characters");
    return result;
  } catch (const std::exception&) {
    throw std::runtime_error(option + " expects a number, got: " + value);
  }
}

std::uint64_t parseUint(const std::string& option, const std::string& value) {
  try {
    std::size_t consumed = 0;
    const unsigned long long result = std::stoull(value, &consumed);
    if (consumed != value.size()) throw std::invalid_argument("trailing characters");
    return static_cast<std::uint64_t>(result);
  } catch (const std::exception&) {
    throw std::runtime_error(option + " expects an integer, got: " + value);
  }
}

std::pair<std::string, std::string> splitOption(std::string_view argument) {
  const auto equals = argument.find('=');
  if (equals == std::string_view::npos) {
    return {std::string(argument), {}};
  }
  return {std::string(argument.substr(0, equals)),
          std::string(argument.substr(equals + 1))};
}

}  // namespace

Options parseOptions(int argc, char** argv) {
  Options options;
  std::vector<std::string> positional;

  auto takeValue = [&](int& index, const std::string& option,
                       const std::string& inline_value) -> std::string {
    if (!inline_value.empty()) return inline_value;
    if (index + 1 >= argc) throw std::runtime_error(option + " requires a value");
    return argv[++index];
  };

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--") {
      for (++i; i < argc; ++i) positional.emplace_back(argv[i]);
      break;
    }
    if (argument.empty() || argument[0] != '-') {
      positional.push_back(argument);
      continue;
    }

    const auto [option, inline_value] = splitOption(argument);
    if (option == "-h" || option == "--help") {
      options.help = true;
    } else if (option == "-i" || option == "--input" || option == "--records") {
      options.input_path = takeValue(i, option, inline_value);
    } else if (option == "--archive" || option == "--reference-archive") {
      options.archive_path = takeValue(i, option, inline_value);
    } else if (option == "--conclusions" || option == "--differences-reference" ||
               option == "--manual-conclusions") {
      options.conclusions_path = takeValue(i, option, inline_value);
    } else if (option == "-o" || option == "--output" || option == "--json") {
      options.output_path = takeValue(i, option, inline_value);
    } else if (option == "--batch-csv") {
      options.batch_csv_path = takeValue(i, option, inline_value);
    } else if (option == "--exclusions-csv") {
      options.exclusions_csv_path = takeValue(i, option, inline_value);
    } else if (option == "--recommendations-csv") {
      options.recommendations_csv_path = takeValue(i, option, inline_value);
    } else if (option == "--pairwise-csv") {
      options.pairwise_csv_path = takeValue(i, option, inline_value);
    } else if (option == "--delimiter") {
      const std::string value = takeValue(i, option, inline_value);
      if (value == "tab" || value == "\\t") {
        options.delimiter = '\t';
      } else if (!value.empty()) {
        options.delimiter = value[0];
      }
    } else if (option == "--coverage-target") {
      options.coverage_target = parseDouble(option, takeValue(i, option, inline_value));
    } else if (option == "--coverage-sufficiency" ||
               option == "--sufficiency-threshold") {
      options.coverage_sufficiency =
          parseDouble(option, takeValue(i, option, inline_value));
    } else if (option == "--low-coverage-cutoff") {
      options.low_coverage_cutoff =
          parseDouble(option, takeValue(i, option, inline_value));
    } else if (option == "--archive-band") {
      options.archive_band = parseDouble(option, takeValue(i, option, inline_value));
    } else if (option == "--fdr") {
      options.fdr = parseDouble(option, takeValue(i, option, inline_value));
    } else if (option == "--min-rate-ratio") {
      options.min_rate_ratio = parseDouble(option, takeValue(i, option, inline_value));
    } else if (option == "--min-test-support") {
      options.min_test_support =
          parseUint(option, takeValue(i, option, inline_value));
    } else if (option == "--workday-hours") {
      options.workday_hours = parseDouble(option, takeValue(i, option, inline_value));
    } else if (option == "--emit-all-pairs") {
      options.emit_all_pairs = true;
    } else if (option == "--quiet") {
      options.quiet = true;
    } else {
      throw std::runtime_error("unknown option: " + argument);
    }
  }

  if (options.input_path.empty() && !positional.empty()) {
    options.input_path = positional.front();
  }
  if (options.input_path.empty()) {
    options.input_path = findFirst({"records.csv", "recaptures.csv", "captures.csv",
                                    "events.csv", "data.csv", "input.csv"});
  }
  if (options.input_path.empty()) {
    options.input_path = findMatching(
        {}, {"archive", "equal", "historical", "conclusion", "manual", "confirmed",
             "reference", "report", "pairwise"},
        {".csv", ".tsv", ".txt"});
  }
  if (options.archive_path.empty()) {
    options.archive_path = findFirst(
        {"archive.csv", "equal_round_archive.csv", "historical_archive.csv",
         "reference_archive.csv", "archived_proportions.csv",
         "equal_weight_archive.csv", "historical_equal_round.csv",
         "archive_proportions.csv"});
  }
  if (options.archive_path.empty()) {
    options.archive_path = findMatching(
        {"archive", "equalround", "historical", "equalweight"},
        {"conclusion", "manual", "confirmed", "report", "pairwise"},
        {".csv", ".tsv", ".txt"});
  }
  if (options.conclusions_path.empty()) {
    options.conclusions_path = findFirst(
        {"conclusions.csv", "manual_conclusions.csv", "reference_conclusions.csv",
         "confirmed_differences.csv", "confirmed_pairs.csv", "manual_review.csv"});
  }
  if (options.conclusions_path.empty()) {
    options.conclusions_path = findMatching(
        {"conclusion", "manual", "confirmed", "review", "difference"},
        {"report", "pairwise", "archive", "equalround"},
        {".csv", ".tsv", ".txt"});
  }

  if (options.coverage_target <= 0.0) {
    throw std::runtime_error("--coverage-target must be positive");
  }
  if (options.coverage_sufficiency < 0.0 || options.coverage_sufficiency > 1.0) {
    throw std::runtime_error("--coverage-sufficiency must be in [0, 1]");
  }
  if (options.archive_band < 0.0) {
    throw std::runtime_error("--archive-band must be non-negative");
  }
  if (options.workday_hours <= 0.0) {
    throw std::runtime_error("--workday-hours must be positive");
  }
  if (!options.help && options.input_path.empty()) {
    throw std::runtime_error(
        "no input file found; pass --input <records.csv> or create records.csv");
  }
  return options;
}

void printUsage(const char* program) {
  std::cout
      << "Usage: " << program << " --input records.csv [options]\n\n"
      << "Required input columns (aliases accepted):\n"
      << "  ring/individual id, fledging batch id, first-mark date,\n"
      << "  recapture round date, net effort (net-hours), record status.\n\n"
      << "Options:\n"
      << "  -i, --input PATH              long or wide recapture table\n"
      << "      --archive PATH            equal-round archive (CSV/TSV)\n"
      << "      --conclusions PATH        manually confirmed pair differences\n"
      << "  -o, --output PATH             JSON report, '-' for stdout (default report.json)\n"
      << "      --batch-csv PATH          per-batch CSV export\n"
      << "      --exclusions-csv PATH      per-batch exclusion CSV export\n"
      << "      --recommendations-csv P   next-season recommendation CSV export\n"
      << "      --pairwise-csv PATH       all pair tests CSV export\n"
      << "      --delimiter CHAR          input delimiter (default: auto)\n"
      << "      --coverage-target N       effective recapture target (default 24)\n"
      << "      --coverage-sufficiency X  recommendation cutoff (default 0.40)\n"
      << "      --archive-band X          max archive calibration shift (default 0.019)\n"
      << "      --fdr X                   BH false-discovery rate (default 0.02)\n"
      << "      --min-rate-ratio X        minimum rate ratio (default 1.20)\n"
      << "      --min-test-support N      minimum valid recaptures per batch (default 1)\n"
      << "      --workday-hours X         netting hours per field day (default 8)\n"
      << "      --emit-all-pairs          include non-significant pair tests in JSON\n"
      << "      --quiet                   suppress the terminal summary\n";
}

}  // namespace gsb
