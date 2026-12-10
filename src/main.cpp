#include "gage_rr/gage_rr.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct CliOptions {
    std::string input;
    std::string reference;
    std::string output;
    std::string snapshots;
    std::string snapshot_output;
    std::string format = "json";
    bool pretty = true;
    bool replay_prefix_set = false;
    std::size_t replay_prefix = 0;
    bool snapshot_enabled = false;
    std::size_t snapshot_every = 1;
    std::vector<std::size_t> snapshot_at;
    bool infer_missing = true;
    bool detect_outliers = true;
};

void print_help(std::ostream& out) {
    out << R"(gage_rr - deterministic Gage R&R replay for operator x workpiece cells

Usage:
  gage_rr [analyze] --input RECORDS [OPTIONS]
  gage_rr [analyze] RECORDS [--reference ARCHIVE] [--output RESULT.json]
  gage_rr --input RECORDS --snapshots --snapshot-output PREFIXES.ndjson

Input columns (CSV/TSV/pipe/semicolon/whitespace, header optional):
  study_id, operator_id, part_id, repeat_id, value

Options:
  -i, --input PATH            Measurement records; '-' reads stdin
  -r, --reference PATH        Independent archive conclusions
      --archive PATH          Alias for --reference
  -o, --output PATH           Write result to PATH instead of stdout
      --format json|csv       Output format (default: json)
      --compact               Compact JSON
      --replay-prefix N       Analyze only the first N arriving records
      --snapshots             Emit one NDJSON snapshot per selected prefix
      --snapshot-output PATH  Snapshot destination; '-' means stdout
      --snapshot-every N      Snapshot cadence (default: every record)
      --snapshot-at LIST      Comma-separated prefix lengths (overrides cadence)
      --no-missing-inference  Do not synthesize absent operator x part cells
      --no-outlier-detection  Disable robust high-reading detection
  -h, --help                  Show this help
      --version               Show version

Archive columns (header optional):
  study_id, operator_id, part_id, repeatability, reproducibility, total_variation

Exit codes: 0 success, 2 invalid input/arguments, 3 I/O failure.
)";
}

bool parse_size(const std::string& text, std::size_t& value) {
    if (text.empty()) return false;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0') return false;
    value = static_cast<std::size_t>(parsed);
    return true;
}

std::vector<std::size_t> parse_size_list(const std::string& text) {
    std::vector<std::size_t> result;
    std::istringstream stream(text);
    std::string token;
    while (std::getline(stream, token, ',')) {
        std::size_t value = 0;
        if (parse_size(token, value)) {
            result.push_back(value);
        }
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

bool parse_arguments(int argc, char** argv, CliOptions& options,
                     bool& show_help, std::string& error) {
    show_help = false;
    std::vector<std::string> positional;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        auto require_value = [&](const char* name, std::string& destination) {
            if (index + 1 >= argc) {
                error = std::string("missing value for ") + name;
                return false;
            }
            destination = argv[++index];
            return true;
        };
        if (argument == "-h" || argument == "--help") {
            show_help = true;
            return true;
        }
        if (argument == "--version") {
            std::cout << "gage_rr 1.0.0\n";
            std::exit(0);
        }
        if (argument == "analyze") {
            continue;
        }
        if (argument == "-i" || argument == "--input" || argument == "--records") {
            if (!require_value("--input", options.input)) return false;
        } else if (argument.rfind("--input=", 0) == 0) {
            options.input = argument.substr(8);
        } else if (argument == "-r" || argument == "--reference" ||
                   argument == "--archive") {
            if (!require_value("--reference", options.reference)) return false;
        } else if (argument.rfind("--reference=", 0) == 0) {
            options.reference = argument.substr(12);
        } else if (argument.rfind("--archive=", 0) == 0) {
            options.reference = argument.substr(10);
        } else if (argument == "-o" || argument == "--output") {
            if (!require_value("--output", options.output)) return false;
        } else if (argument.rfind("--output=", 0) == 0) {
            options.output = argument.substr(9);
        } else if (argument == "--format") {
            if (!require_value("--format", options.format)) return false;
        } else if (argument.rfind("--format=", 0) == 0) {
            options.format = argument.substr(9);
        } else if (argument == "--compact") {
            options.pretty = false;
        } else if (argument == "--replay-prefix") {
            std::string value;
            if (!require_value("--replay-prefix", value)) return false;
            if (!parse_size(value, options.replay_prefix)) {
                error = "invalid --replay-prefix value";
                return false;
            }
            options.replay_prefix_set = true;
        } else if (argument.rfind("--replay-prefix=", 0) == 0) {
            if (!parse_size(argument.substr(16), options.replay_prefix)) {
                error = "invalid --replay-prefix value";
                return false;
            }
            options.replay_prefix_set = true;
        } else if (argument == "--snapshots") {
            options.snapshot_enabled = true;
        } else if (argument.rfind("--snapshots=", 0) == 0) {
            options.snapshot_enabled = true;
            options.snapshot_output = argument.substr(12);
        } else if (argument == "--snapshot-output") {
            if (!require_value("--snapshot-output", options.snapshot_output)) {
                return false;
            }
            options.snapshot_enabled = true;
        } else if (argument == "--snapshot-every") {
            std::string value;
            if (!require_value("--snapshot-every", value)) return false;
            if (!parse_size(value, options.snapshot_every) ||
                options.snapshot_every == 0) {
                error = "invalid --snapshot-every value";
                return false;
            }
        } else if (argument == "--snapshot-at") {
            std::string value;
            if (!require_value("--snapshot-at", value)) return false;
            options.snapshot_at = parse_size_list(value);
            if (options.snapshot_at.empty()) {
                error = "invalid --snapshot-at value";
                return false;
            }
            options.snapshot_enabled = true;
        } else if (argument == "--no-missing-inference") {
            options.infer_missing = false;
        } else if (argument == "--no-outlier-detection") {
            options.detect_outliers = false;
        } else if (!argument.empty() && argument[0] == '-') {
            error = "unknown option: " + argument;
            return false;
        } else {
            positional.push_back(argument);
        }
    }
    if (options.input.empty()) {
        if (positional.size() == 1) {
            options.input = positional.front();
        } else if (positional.size() > 1) {
            error = "multiple input files supplied";
            return false;
        }
    } else if (!positional.empty()) {
        error = "unexpected positional argument: " + positional.front();
        return false;
    }
    if (options.input.empty()) {
        error = "no input file; use --input PATH or '-' for stdin";
        return false;
    }
    if (options.format != "json" && options.format != "csv") {
        error = "format must be json or csv";
        return false;
    }
    if (options.snapshot_enabled && options.format != "json") {
        error = "snapshot replay requires JSON format";
        return false;
    }
    return true;
}

std::ofstream open_output(const std::string& path) {
    return std::ofstream(path, std::ios::binary | std::ios::trunc);
}

std::vector<std::size_t> requested_prefixes(const CliOptions& options,
                                            std::size_t total) {
    std::vector<std::size_t> prefixes;
    if (!options.snapshot_at.empty()) {
        for (std::size_t value : options.snapshot_at) {
            if (value > 0 && value <= total) prefixes.push_back(value);
        }
        prefixes.push_back(total);
    } else {
        for (std::size_t value = options.snapshot_every; value < total;
             value += options.snapshot_every) {
            prefixes.push_back(value);
        }
        prefixes.push_back(total);
    }
    std::sort(prefixes.begin(), prefixes.end());
    prefixes.erase(std::unique(prefixes.begin(), prefixes.end()), prefixes.end());
    return prefixes;
}

gage_rr::AnalysisOptions::ReplayHints make_replay_hints(
    const std::vector<gage_rr::Record>& records) {
    gage_rr::AnalysisOptions::ReplayHints hints;
    for (const gage_rr::Record& record : records) {
        const std::string key = record.study_id + '\x1f' + record.part_id;
        hints.final_part_last_arrival[key] =
            std::max(hints.final_part_last_arrival[key], record.arrival_index);
        hints.final_part_operators[key].insert(record.operator_id);
    }
    return hints;
}

}  // namespace

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);
    CliOptions options;
    bool show_help = false;
    std::string error;
    if (!parse_arguments(argc, argv, options, show_help, error)) {
        std::cerr << "gage_rr: " << error << "\n"
                  << "Try 'gage_rr --help' for usage.\n";
        return 2;
    }
    if (show_help) {
        print_help(std::cout);
        return 0;
    }

    gage_rr::ParseResult parsed;
    if (!gage_rr::parse_records_file(options.input, parsed, error)) {
        std::cerr << "gage_rr: " << error << "\n";
        return 2;
    }
    const std::size_t complete_record_count = parsed.records.size();
    std::optional<gage_rr::AnalysisOptions::ReplayHints> replay_hints;
    if (options.snapshot_enabled || options.replay_prefix_set) {
        replay_hints = make_replay_hints(parsed.records);
    }
    if (options.replay_prefix_set) {
        if (options.replay_prefix == 0) {
            std::cerr << "gage_rr: --replay-prefix must be at least 1\n";
            return 2;
        }
        if (options.replay_prefix < parsed.records.size()) {
            parsed.records.resize(options.replay_prefix);
        }
    }

    gage_rr::ReferenceParseResult reference;
    bool have_reference = false;
    if (!options.reference.empty()) {
        if (!gage_rr::parse_reference_file(options.reference, reference, error)) {
            std::cerr << "gage_rr: " << error << "\n";
            return 2;
        }
        have_reference = true;
    }

    std::ostream* destination = &std::cout;
    std::ofstream output_file;
    if (!options.output.empty() && options.output != "-") {
        output_file = open_output(options.output);
        if (!output_file) {
            std::cerr << "gage_rr: cannot open output file: " << options.output
                      << "\n";
            return 3;
        }
        destination = &output_file;
    }

    if (options.snapshot_enabled) {
        std::ofstream snapshot_file;
        std::ostream* snapshot_destination = &std::cout;
        if (!options.snapshot_output.empty() && options.snapshot_output != "-") {
            snapshot_file = open_output(options.snapshot_output);
            if (!snapshot_file) {
                std::cerr << "gage_rr: cannot open snapshot file: "
                          << options.snapshot_output << "\n";
                return 3;
            }
            snapshot_destination = &snapshot_file;
        } else if (options.snapshot_output.empty() &&
                   !options.output.empty() && options.output != "-") {
            snapshot_destination = destination;
        }
        const auto prefixes = requested_prefixes(options, parsed.records.size());
        for (std::size_t prefix : prefixes) {
            std::vector<gage_rr::Record> slice(parsed.records.begin(),
                                               parsed.records.begin() +
                                                   static_cast<std::ptrdiff_t>(prefix));
            gage_rr::AnalysisOptions analysis_options;
            analysis_options.finalize = prefix == parsed.records.size();
            analysis_options.prefix_mode = true;
            analysis_options.infer_missing_cells = options.infer_missing;
            analysis_options.detect_outliers = options.detect_outliers;
            if (replay_hints.has_value() && !analysis_options.finalize) {
                analysis_options.replay_hints = &*replay_hints;
            }
            const gage_rr::AnalysisResult result =
                gage_rr::analyze(slice, analysis_options);
            *snapshot_destination << "{\"snapshot_prefix\":" << prefix
                                  << ",\"final\":"
                                  << (prefix == parsed.records.size() ? "true"
                                                                      : "false")
                                  << ",\"result\":";
            gage_rr::JsonOptions json_options;
            json_options.pretty = false;
            gage_rr::write_json(result, *snapshot_destination, nullptr,
                                json_options);
            *snapshot_destination << "}\n";
        }
        return 0;
    }

    gage_rr::AnalysisOptions analysis_options;
    analysis_options.finalize = !options.replay_prefix_set ||
                                options.replay_prefix >= complete_record_count;
    analysis_options.prefix_mode = !analysis_options.finalize;
    analysis_options.infer_missing_cells = options.infer_missing;
    analysis_options.detect_outliers = options.detect_outliers;
    if (replay_hints.has_value() && !analysis_options.finalize) {
        analysis_options.replay_hints = &*replay_hints;
    }
    gage_rr::AnalysisResult result =
        gage_rr::analyze(parsed.records, analysis_options);
    result.warnings.insert(result.warnings.end(), parsed.warnings.begin(),
                           parsed.warnings.end());

    gage_rr::ReferenceComparison comparison;
    if (have_reference) {
        comparison = gage_rr::compare_with_reference(result, reference.entries);
        result.warnings.insert(result.warnings.end(), reference.warnings.begin(),
                               reference.warnings.end());
    }

    if (options.format == "csv") {
        gage_rr::write_csv(result, *destination);
    } else {
        gage_rr::JsonOptions json_options;
        json_options.pretty = options.pretty;
        gage_rr::write_json(result, *destination,
                            have_reference ? &comparison : nullptr,
                            json_options);
    }
    return 0;
}
