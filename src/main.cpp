#include "strain_screen/engine.h"
#include "strain_screen/tsv_io.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using strain_screen::CardinalitySide;
using strain_screen::Corpus;
using strain_screen::ScreenOptions;
using strain_screen::ScreeningEngine;
using strain_screen::Strain;
using strain_screen::StrainResult;
using strain_screen::StrainStatus;
using strain_screen::StrandPolicy;

namespace {

constexpr const char* kVersion = "1.0.0";

void print_usage(std::ostream& out) {
    out << "strain_screen " << kVersion << "\n\n"
        << "Usage:\n"
        << "  strain_screen screen --strains FILE --intervals FILE --targets FILE --out DIR\n"
        << "      [--strand-policy any|same|opposite]\n"
        << "      [--cardinality-side target|strain]\n"
        << "      [--batch-id NAME] [--query-id STRAIN_ID] [--quiet]\n"
        << "  strain_screen query --results DIR|FILE --strain-id STRAIN_ID\n"
        << "  strain_screen summary --results DIR\n"
        << "  strain_screen version\n\n"
        << "The core semantics are documented in docs/FORMAT.md.\n";
}

[[noreturn]] void usage_error(const std::string& message) {
    throw std::runtime_error(message + "\nRun 'strain_screen --help' for usage.");
}

std::string require_value(int argc, char** argv, int* index) {
    if (*index + 1 >= argc) {
        usage_error(std::string("missing value for ") + argv[*index]);
    }
    return argv[++(*index)];
}

std::string json_escape(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char ch : input) {
        switch (ch) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (ch < 0x20) {
                    std::ostringstream escaped;
                    escaped << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                            << static_cast<int>(ch);
                    out += escaped.str();
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

std::string json_quote(const std::string& value) {
    return "\"" + json_escape(value) + "\"";
}

std::string join_ids(const std::vector<std::string>& values) {
    std::string out;
    std::size_t total = 0;
    for (const std::string& value : values) {
        total += value.size() + 1;
    }
    out.reserve(total);
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            out.push_back(',');
        }
        out += values[i];
    }
    return out;
}

std::string json_string_array(const std::vector<std::string>& values) {
    std::string out = "[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            out.push_back(',');
        }
        out += json_quote(values[i]);
    }
    out.push_back(']');
    return out;
}

std::string iso8601_now() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char buffer[40];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S%z", &local);
    return buffer;
}

std::uint64_t fnv1a_update(std::uint64_t hash, const char* data, std::size_t size) {
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= static_cast<unsigned char>(data[i]);
        hash *= kPrime;
    }
    return hash;
}

std::uint64_t fnv1a_update(std::uint64_t hash, const std::string& text) {
    return fnv1a_update(hash, text.data(), text.size());
}

std::string hex64(std::uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

std::uint64_t read_vm_value_kib(const std::string& key, bool* found) {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind(key, 0) != 0) {
            continue;
        }
        std::istringstream input(line.substr(key.size()));
        std::uint64_t value = 0;
        input >> value;
        if (input) {
            *found = true;
            return value;
        }
    }
    *found = false;
    return 0;
}

std::uint64_t peak_rss_kib() {
    bool found = false;
    const std::uint64_t value = read_vm_value_kib("VmHWM:", &found);
    return found ? value : 0;
}

std::uint64_t current_rss_kib() {
    bool found = false;
    const std::uint64_t value = read_vm_value_kib("VmRSS:", &found);
    return found ? value : 0;
}

double ms_between(std::chrono::steady_clock::time_point begin,
                  std::chrono::steady_clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - begin).count();
}

std::string format_double(double value, int precision = 3) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << value;
    return out.str();
}

std::string result_json_line(const StrainResult& result,
                             CardinalitySide side) {
    std::string line;
    line.reserve(512 + result.candidate_target_ids.size() * 16 +
                 result.candidate_interval_ids.size() * 16);
    line += "{\"strain_id\":" + json_quote(result.strain_id);
    line += ",\"medium\":" + json_quote(result.medium);
    line += ",\"status\":";
    line += json_quote(strain_screen::to_string(result.status));
    line += ",\"registered_interval_count\":" +
            std::to_string(result.registered_interval_count);
    line += ",\"unique_interval_count\":" + std::to_string(result.unique_interval_count);
    line += ",\"target_condition_found\":";
    line += result.target_condition_found ? "true" : "false";
    line += ",\"condition_version\":" + json_quote(result.condition_version);
    line += ",\"target_version\":" + json_quote(result.target_version);
    line += ",\"intersection_cardinality\":" +
            std::to_string(result.intersection_cardinality);
    line += ",\"cardinality_side\":";
    line += json_quote(strain_screen::to_string(side));
    line += ",\"candidate_target_count\":" +
            std::to_string(result.target_candidate_count);
    line += ",\"candidate_interval_count\":" +
            std::to_string(result.interval_candidate_count);
    line += ",\"candidate_target_ids\":" + json_string_array(result.candidate_target_ids);
    line += ",\"candidate_interval_ids\":" + json_string_array(result.candidate_interval_ids);
    line += "}";
    return line;
}

struct StatusCounts {
    std::uint64_t normal = 0;
    std::uint64_t empty_intervals = 0;
    std::uint64_t single_interval = 0;
    std::uint64_t all_duplicate_intervals = 0;
    std::uint64_t duplicate_intervals = 0;

    void add(StrainStatus status) {
        switch (status) {
            case StrainStatus::kNormal:
                ++normal;
                break;
            case StrainStatus::kEmptyIntervals:
                ++empty_intervals;
                break;
            case StrainStatus::kSingleInterval:
                ++single_interval;
                break;
            case StrainStatus::kAllDuplicateIntervals:
                ++all_duplicate_intervals;
                break;
            case StrainStatus::kDuplicateIntervals:
                ++duplicate_intervals;
                break;
        }
    }
};

struct Timing {
    double load_ms = 0.0;
    double screen_ms = 0.0;
    double write_ms = 0.0;
    double batch_total_ms = 0.0;
};

struct ConditionSummary {
    std::string medium;
    bool target_condition_found = false;
    std::string condition_version;
    std::string target_version;
    std::uint64_t target_interval_count = 0;
    std::uint64_t strain_count = 0;
};

struct BatchStats {
    std::uint64_t declared_strain_count = 0;
    std::uint64_t processed_strain_count = 0;
    std::uint64_t declared_interval_count = 0;
    std::uint64_t processed_interval_count = 0;
    std::uint64_t unique_interval_count_sum = 0;
    std::uint64_t target_condition_missing_strain_count = 0;
    std::uint64_t target_candidate_membership_count = 0;
    std::uint64_t interval_candidate_membership_count = 0;
    std::uint64_t result_hash = 1469598103934665603ULL;
    StatusCounts status_counts;
    std::vector<ConditionSummary> conditions;
};

BatchStats collect_stats(const Corpus& corpus,
                         const std::vector<StrainResult>& results) {
    BatchStats stats;
    stats.declared_strain_count = corpus.strains.size();
    stats.processed_strain_count = results.size();
    std::unordered_map<std::string, std::size_t> condition_by_medium;
    for (const auto& target_set : corpus.target_sets) {
        condition_by_medium.emplace(target_set.medium, stats.conditions.size());
        ConditionSummary condition;
        condition.medium = target_set.medium;
        condition.target_interval_count = target_set.intervals.size();
        stats.conditions.push_back(std::move(condition));
    }

    for (const Strain& strain : corpus.strains) {
        stats.declared_interval_count +=
            strain.declared_interval_count_present ? strain.declared_interval_count
                                                   : strain.intervals.size();
        stats.processed_interval_count += strain.intervals.size();
        if (!strain.medium.empty()) {
            const auto found = condition_by_medium.find(strain.medium);
            if (found != condition_by_medium.end()) {
                ++stats.conditions[found->second].strain_count;
            }
        }
    }

    for (const StrainResult& result : results) {
        stats.unique_interval_count_sum += result.unique_interval_count;
        stats.target_candidate_membership_count += result.candidate_target_ids.size();
        stats.interval_candidate_membership_count += result.candidate_interval_ids.size();
        stats.status_counts.add(result.status);
        if (!result.target_condition_found) {
            ++stats.target_condition_missing_strain_count;
        }
        if (result.target_condition_found) {
            for (ConditionSummary& condition : stats.conditions) {
                if (condition.medium == result.medium) {
                    condition.target_condition_found = true;
                    condition.condition_version = result.condition_version;
                    condition.target_version = result.target_version;
                    break;
                }
            }
        }
    }

    std::sort(stats.conditions.begin(), stats.conditions.end(),
              [](const ConditionSummary& a, const ConditionSummary& b) {
                  return a.medium < b.medium;
              });
    return stats;
}

std::string summary_json(const Corpus& corpus,
                         const BatchStats& stats,
                         const ScreeningEngine& engine,
                         const std::string& batch_id,
                         const Timing& timing,
                         std::uint64_t peak_kib,
                         std::uint64_t current_kib) {
    const auto& options = engine.options();
    std::ostringstream out;
    out << "{\n";
    out << "  \"schema\": \"strain_screen.summary.v1\",\n";
    out << "  \"batch_id\": " << json_quote(batch_id) << ",\n";
    out << "  \"generated_at\": " << json_quote(iso8601_now()) << ",\n";
    out << "  \"input\": {\n";
    out << "    \"strains\": " << json_quote(corpus.strains_path) << ",\n";
    out << "    \"intervals\": " << json_quote(corpus.intervals_path) << ",\n";
    out << "    \"targets\": " << json_quote(corpus.targets_path) << "\n";
    out << "  },\n";
    out << "  \"declared_strain_count\": " << stats.declared_strain_count << ",\n";
    out << "  \"processed_strain_count\": " << stats.processed_strain_count << ",\n";
    out << "  \"silently_skipped_strain_count\": "
        << (stats.declared_strain_count - std::min(stats.declared_strain_count,
                                                   stats.processed_strain_count))
        << ",\n";
    out << "  \"declared_interval_count\": " << stats.declared_interval_count << ",\n";
    out << "  \"processed_interval_count\": " << stats.processed_interval_count << ",\n";
    out << "  \"unique_interval_count_sum\": " << stats.unique_interval_count_sum << ",\n";
    out << "  \"status_counts\": {\n";
    out << "    \"normal\": " << stats.status_counts.normal << ",\n";
    out << "    \"empty_intervals\": " << stats.status_counts.empty_intervals << ",\n";
    out << "    \"single_interval\": " << stats.status_counts.single_interval << ",\n";
    out << "    \"all_duplicate_intervals\": "
        << stats.status_counts.all_duplicate_intervals << ",\n";
    out << "    \"duplicate_intervals\": " << stats.status_counts.duplicate_intervals << "\n";
    out << "  },\n";
    out << "  \"target_condition_missing_strain_count\": "
        << stats.target_condition_missing_strain_count << ",\n";
    out << "  \"target_candidate_membership_count\": "
        << stats.target_candidate_membership_count << ",\n";
    out << "  \"interval_candidate_membership_count\": "
        << stats.interval_candidate_membership_count << ",\n";
    out << "  \"options\": {\n";
    out << "    \"strand_policy\": "
        << json_quote(strain_screen::to_string(options.strand_policy)) << ",\n";
    out << "    \"cardinality_side\": "
        << json_quote(strain_screen::to_string(options.cardinality_side)) << ",\n";
    out << "    \"coordinate_semantics\": \"closed_inclusive\"\n";
    out << "  },\n";
    out << "  \"used_conditions\": [\n";
    for (std::size_t i = 0; i < stats.conditions.size(); ++i) {
        const ConditionSummary& condition = stats.conditions[i];
        out << "    {\"medium\": " << json_quote(condition.medium)
            << ", \"target_condition_found\": "
            << (condition.target_condition_found ? "true" : "false")
            << ", \"condition_version\": " << json_quote(condition.condition_version)
            << ", \"target_version\": " << json_quote(condition.target_version)
            << ", \"target_interval_count\": " << condition.target_interval_count
            << ", \"strain_count\": " << condition.strain_count << "}";
        if (i + 1 != stats.conditions.size()) {
            out << ",";
        }
        out << "\n";
    }
    out << "  ],\n";
    out << "  \"timing_ms\": {\n";
    out << "    \"load\": " << format_double(timing.load_ms) << ",\n";
    out << "    \"screen\": " << format_double(timing.screen_ms) << ",\n";
    out << "    \"write\": " << format_double(timing.write_ms) << ",\n";
    out << "    \"batch_total\": " << format_double(timing.batch_total_ms) << "\n";
    out << "  },\n";
    out << "  \"batch_elapsed_ms\": " << format_double(timing.batch_total_ms) << ",\n";
    out << "  \"peak_rss_kib\": " << peak_kib << ",\n";
    out << "  \"peak_rss_mib\": " << format_double(static_cast<double>(peak_kib) / 1024.0)
        << ",\n";
    out << "  \"current_rss_kib\": " << current_kib << ",\n";
    out << "  \"result_fnv1a64\": " << json_quote(hex64(stats.result_hash)) << ",\n";
    out << "  \"no_silent_skip\": "
        << ((stats.declared_strain_count == stats.processed_strain_count) ? "true" : "false")
        << "\n";
    out << "}\n";
    return out.str();
}

std::string summary_text(const Corpus& corpus,
                         const BatchStats& stats,
                         const ScreeningEngine& engine,
                         const std::string& batch_id,
                         const Timing& timing,
                         std::uint64_t peak_kib) {
    std::ostringstream out;
    out << "strain_screen batch summary\n";
    out << "batch_id=" << batch_id << "\n";
    out << "strains declared=" << stats.declared_strain_count
        << " processed=" << stats.processed_strain_count
        << " silently_skipped="
        << (stats.declared_strain_count - stats.processed_strain_count) << "\n";
    out << "intervals declared=" << stats.declared_interval_count
        << " processed=" << stats.processed_interval_count
        << " unique_sum=" << stats.unique_interval_count_sum << "\n";
    out << "status normal=" << stats.status_counts.normal
        << " empty_intervals=" << stats.status_counts.empty_intervals
        << " single_interval=" << stats.status_counts.single_interval
        << " all_duplicate_intervals=" << stats.status_counts.all_duplicate_intervals
        << " duplicate_intervals=" << stats.status_counts.duplicate_intervals << "\n";
    out << "condition_missing_strains=" << stats.target_condition_missing_strain_count
        << " target_candidate_memberships=" << stats.target_candidate_membership_count
        << " interval_candidate_memberships=" << stats.interval_candidate_membership_count
        << "\n";
    out << "strand_policy=" << strain_screen::to_string(engine.options().strand_policy)
        << " cardinality_side=" << strain_screen::to_string(engine.options().cardinality_side)
        << " coordinates=closed_inclusive\n";
    for (const ConditionSummary& condition : stats.conditions) {
        out << "condition medium=" << condition.medium
            << " found=" << (condition.target_condition_found ? "true" : "false")
            << " condition_version=" << condition.condition_version
            << " target_version=" << condition.target_version
            << " targets=" << condition.target_interval_count
            << " strains=" << condition.strain_count << "\n";
    }
    out << "timing_ms load=" << format_double(timing.load_ms)
        << " screen=" << format_double(timing.screen_ms)
        << " write=" << format_double(timing.write_ms)
        << " batch_total=" << format_double(timing.batch_total_ms) << "\n";
    out << "peak_rss_kib=" << peak_kib
        << " peak_rss_mib=" << format_double(static_cast<double>(peak_kib) / 1024.0) << "\n";
    out << "input_strains=" << corpus.strains_path << "\n";
    out << "input_intervals=" << corpus.intervals_path << "\n";
    out << "input_targets=" << corpus.targets_path << "\n";
    return out.str();
}

void check_stream(const std::ofstream& stream, const fs::path& path) {
    if (!stream) {
        throw std::runtime_error("failed while writing " + path.string());
    }
}

struct ScreenArgs {
    std::string strains_path;
    std::string intervals_path;
    std::string targets_path;
    std::string out_dir;
    std::string batch_id;
    std::string query_id;
    ScreenOptions options;
    bool quiet = false;
};

ScreenArgs parse_screen_args(int argc, char** argv, int start) {
    ScreenArgs args;
    for (int i = start; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--strains") {
            args.strains_path = require_value(argc, argv, &i);
        } else if (arg == "--intervals") {
            args.intervals_path = require_value(argc, argv, &i);
        } else if (arg == "--targets") {
            args.targets_path = require_value(argc, argv, &i);
        } else if (arg == "--out" || arg == "--output") {
            args.out_dir = require_value(argc, argv, &i);
        } else if (arg == "--batch-id") {
            args.batch_id = require_value(argc, argv, &i);
        } else if (arg == "--query-id") {
            args.query_id = require_value(argc, argv, &i);
        } else if (arg == "--strand-policy") {
            const std::string value = require_value(argc, argv, &i);
            if (!strain_screen::parse_strand_policy(value, &args.options.strand_policy)) {
                usage_error("invalid --strand-policy: " + value);
            }
        } else if (arg == "--cardinality-side") {
            const std::string value = require_value(argc, argv, &i);
            if (!strain_screen::parse_cardinality_side(value,
                                                       &args.options.cardinality_side)) {
                usage_error("invalid --cardinality-side: " + value);
            }
        } else if (arg == "--quiet") {
            args.quiet = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            std::exit(0);
        } else {
            usage_error("unknown option: " + arg);
        }
    }
    if (args.strains_path.empty() || args.intervals_path.empty() ||
        args.targets_path.empty() || args.out_dir.empty()) {
        usage_error("screen requires --strains, --intervals, --targets and --out");
    }
    if (args.batch_id.empty()) {
        args.batch_id = fs::path(args.strains_path).stem().string();
    }
    return args;
}

void write_text_file(const fs::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("cannot open " + path.string());
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    check_stream(out, path);
}

bool json_extract_string(const std::string& line,
                         const std::string& key,
                         std::string* value) {
    const std::string needle = "\"" + key + "\"";
    std::size_t position = line.find(needle);
    if (position == std::string::npos) {
        return false;
    }
    position += needle.size();
    while (position < line.size() &&
           std::isspace(static_cast<unsigned char>(line[position]))) {
        ++position;
    }
    if (position >= line.size() || line[position] != ':') {
        return false;
    }
    ++position;
    while (position < line.size() &&
           std::isspace(static_cast<unsigned char>(line[position]))) {
        ++position;
    }
    if (position >= line.size() || line[position] != '"') {
        return false;
    }
    ++position;
    std::string out;
    while (position < line.size()) {
        const char ch = line[position++];
        if (ch == '"') {
            *value = std::move(out);
            return true;
        }
        if (ch != '\\') {
            out.push_back(ch);
            continue;
        }
        if (position >= line.size()) {
            return false;
        }
        const char escaped = line[position++];
        switch (escaped) {
            case '"':
            case '\\':
            case '/':
                out.push_back(escaped);
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                if (position + 4 > line.size()) {
                    return false;
                }
                unsigned int code = 0;
                std::istringstream hex(line.substr(position, 4));
                hex >> std::hex >> code;
                if (!hex) {
                    return false;
                }
                position += 4;
                if (code <= 0x7F) {
                    out.push_back(static_cast<char>(code));
                } else {
                    out.push_back('?');
                }
                break;
            }
            default:
                return false;
        }
    }
    return false;
}

std::string resolve_results_jsonl(const std::string& results_path) {
    const fs::path path(results_path);
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        return (path / "strains.jsonl").string();
    }
    return path.string();
}

int run_query(int argc, char** argv, int start) {
    std::string results_path;
    std::string strain_id;
    for (int i = start; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--results") {
            results_path = require_value(argc, argv, &i);
        } else if (arg == "--strain-id" || arg == "--id") {
            strain_id = require_value(argc, argv, &i);
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else {
            usage_error("unknown query option: " + arg);
        }
    }
    if (results_path.empty() || strain_id.empty()) {
        usage_error("query requires --results and --strain-id");
    }
    const std::string jsonl_path = resolve_results_jsonl(results_path);
    std::ifstream input(jsonl_path);
    if (!input) {
        throw std::runtime_error("cannot open " + jsonl_path);
    }
    std::string line;
    while (std::getline(input, line)) {
        std::string found_id;
        if (!json_extract_string(line, "strain_id", &found_id)) {
            continue;
        }
        if (found_id == strain_id) {
            std::cout << line << '\n';
            return 0;
        }
    }
    std::cerr << "strain id not found: " << strain_id << '\n';
    return 3;
}

int run_summary(int argc, char** argv, int start) {
    std::string results_path;
    for (int i = start; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--results") {
            results_path = require_value(argc, argv, &i);
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else {
            usage_error("unknown summary option: " + arg);
        }
    }
    if (results_path.empty()) {
        usage_error("summary requires --results");
    }
    fs::path path(results_path);
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        path /= "summary.txt";
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("cannot open " + path.string());
    }
    std::cout << input.rdbuf();
    return 0;
}

int run_screen(int argc, char** argv, int start) {
    const ScreenArgs args = parse_screen_args(argc, argv, start);
    const auto batch_begin = std::chrono::steady_clock::now();

    const auto load_begin = std::chrono::steady_clock::now();
    const Corpus corpus = strain_screen::load_corpus(args.strains_path,
                                                     args.intervals_path,
                                                     args.targets_path);
    const auto load_end = std::chrono::steady_clock::now();

    const auto screen_begin = std::chrono::steady_clock::now();
    ScreeningEngine engine(corpus.target_sets, args.options);
    const std::vector<StrainResult> results = engine.screen_batch(corpus.strains);
    const auto screen_end = std::chrono::steady_clock::now();

    const fs::path out_dir(args.out_dir);
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    if (ec) {
        throw std::runtime_error("cannot create output directory " + out_dir.string() +
                                 ": " + ec.message());
    }

    const auto write_begin = std::chrono::steady_clock::now();
    std::uint64_t hash = 1469598103934665603ULL;
    {
        const fs::path jsonl_path = out_dir / "strains.jsonl";
        std::ofstream jsonl(jsonl_path, std::ios::binary | std::ios::trunc);
        if (!jsonl) {
            throw std::runtime_error("cannot open " + jsonl_path.string());
        }
        for (const StrainResult& result : results) {
            const std::string line = result_json_line(result, args.options.cardinality_side);
            jsonl.write(line.data(), static_cast<std::streamsize>(line.size()));
            jsonl.put('\n');
            hash = fnv1a_update(hash, line);
            hash = fnv1a_update(hash, "\n", 1);
        }
        jsonl.flush();
        check_stream(jsonl, jsonl_path);
    }

    {
        const fs::path strains_path = out_dir / "strains.tsv";
        std::ofstream strains(strains_path, std::ios::binary | std::ios::trunc);
        if (!strains) {
            throw std::runtime_error("cannot open " + strains_path.string());
        }
        strains << "strain_id\tmedium\tstatus\tregistered_interval_count\tunique_interval_count"
                   "\ttarget_condition_found\tcondition_version\ttarget_version"
                   "\tcandidate_target_count\tcandidate_interval_count\tintersection_cardinality"
                   "\tcandidate_target_ids\tcandidate_interval_ids\n";
        for (const StrainResult& result : results) {
            strains << result.strain_id << '\t' << result.medium << '\t'
                    << strain_screen::to_string(result.status) << '\t'
                    << result.registered_interval_count << '\t'
                    << result.unique_interval_count << '\t'
                    << (result.target_condition_found ? "true" : "false") << '\t'
                    << result.condition_version << '\t' << result.target_version << '\t'
                    << result.target_candidate_count << '\t'
                    << result.interval_candidate_count << '\t'
                    << result.intersection_cardinality << '\t'
                    << join_ids(result.candidate_target_ids) << '\t'
                    << join_ids(result.candidate_interval_ids) << '\n';
        }
        strains.flush();
        check_stream(strains, strains_path);
    }

    {
        const fs::path ranking_path = out_dir / "ranking.tsv";
        std::ofstream ranking(ranking_path, std::ios::binary | std::ios::trunc);
        if (!ranking) {
            throw std::runtime_error("cannot open " + ranking_path.string());
        }
        ranking << "rank\tstrain_id\tmedium\tstatus\tintersection_cardinality"
                   "\tcandidate_target_count\tcandidate_interval_count"
                   "\ttarget_condition_version\ttarget_set_version\n";
        for (std::size_t i = 0; i < results.size(); ++i) {
            const StrainResult& result = results[i];
            ranking << (i + 1) << '\t' << result.strain_id << '\t' << result.medium
                    << '\t' << strain_screen::to_string(result.status) << '\t'
                    << result.intersection_cardinality << '\t'
                    << result.target_candidate_count << '\t'
                    << result.interval_candidate_count << '\t'
                    << result.condition_version << '\t' << result.target_version << '\n';
        }
        ranking.flush();
        check_stream(ranking, ranking_path);
    }

    {
        const fs::path candidates_path = out_dir / "candidate_targets.tsv";
        std::ofstream candidates(candidates_path, std::ios::binary | std::ios::trunc);
        if (!candidates) {
            throw std::runtime_error("cannot open " + candidates_path.string());
        }
        candidates << "strain_id\ttarget_id\n";
        for (const StrainResult& result : results) {
            for (const std::string& target_id : result.candidate_target_ids) {
                candidates << result.strain_id << '\t' << target_id << '\n';
            }
        }
        candidates.flush();
        check_stream(candidates, candidates_path);
    }

    {
        const fs::path path = out_dir / "candidate_intervals.tsv";
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) {
            throw std::runtime_error("cannot open " + path.string());
        }
        output << "strain_id\tinterval_id\n";
        for (const StrainResult& result : results) {
            for (const std::string& interval_id : result.candidate_interval_ids) {
                output << result.strain_id << '\t' << interval_id << '\n';
            }
        }
        output.flush();
        check_stream(output, path);
    }

    {
        const fs::path path = out_dir / "strain_index.tsv";
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) {
            throw std::runtime_error("cannot open " + path.string());
        }
        output << "strain_id\trank\tintersection_cardinality\tstatus\n";
        for (std::size_t i = 0; i < results.size(); ++i) {
            output << results[i].strain_id << '\t' << (i + 1) << '\t'
                   << results[i].intersection_cardinality << '\t'
                   << strain_screen::to_string(results[i].status) << '\n';
        }
        output.flush();
        check_stream(output, path);
    }
    const auto write_end = std::chrono::steady_clock::now();

    const std::uint64_t peak_kib = peak_rss_kib();
    const std::uint64_t current_kib = current_rss_kib();
    BatchStats stats = collect_stats(corpus, results);
    stats.result_hash = hash;

    Timing timing;
    timing.load_ms = ms_between(load_begin, load_end);
    timing.screen_ms = ms_between(screen_begin, screen_end);
    timing.write_ms = ms_between(write_begin, write_end);
    timing.batch_total_ms = ms_between(batch_begin, write_end);

    write_text_file(out_dir / "summary.json",
                    summary_json(corpus, stats, engine, args.batch_id,
                                 timing, peak_kib, current_kib));
    write_text_file(out_dir / "summary.txt",
                    summary_text(corpus, stats, engine, args.batch_id,
                                 timing, peak_kib));

    if (!args.quiet) {
        std::cout << "STRAIN_SCREEN ok batch_id=" << args.batch_id
                  << " strains=" << stats.processed_strain_count
                  << " intervals=" << stats.processed_interval_count
                  << " conditions=" << stats.conditions.size()
                  << " batch_ms=" << format_double(timing.batch_total_ms)
                  << " peak_rss_mib="
                  << format_double(static_cast<double>(peak_kib) / 1024.0)
                  << " no_silent_skip="
                  << (stats.declared_strain_count == stats.processed_strain_count ? "true"
                                                                                  : "false")
                  << " out=" << out_dir.string() << '\n';
    }

    if (!args.query_id.empty()) {
        for (const StrainResult& result : results) {
            if (result.strain_id == args.query_id) {
                std::cout << result_json_line(result, args.options.cardinality_side) << '\n';
                return 0;
            }
        }
        std::cerr << "strain id not found: " << args.query_id << '\n';
        return 3;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc <= 1) {
            print_usage(std::cerr);
            return 2;
        }
        const std::string command = argv[1];
        if (command == "--help" || command == "-h" || command == "help") {
            print_usage(std::cout);
            return 0;
        }
        if (command == "version" || command == "--version") {
            std::cout << "strain_screen " << kVersion << '\n';
            return 0;
        }
        if (command == "screen" || command == "run" || command == "analyze") {
            return run_screen(argc, argv, 2);
        }
        if (command == "query" || command == "get") {
            return run_query(argc, argv, 2);
        }
        if (command == "summary" || command == "inspect") {
            return run_summary(argc, argv, 2);
        }
        if (command.rfind("--", 0) == 0) {
            return run_screen(argc, argv, 1);
        }
        usage_error("unknown command: " + command);
    } catch (const std::exception& error) {
        std::cerr << "strain_screen: " << error.what() << '\n';
        return 2;
    }
}
