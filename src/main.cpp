#include "rsdiag/diagnostic.hpp"
#include "rsdiag/io.hpp"
#include "rsdiag/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

using rsdiag::BatchRecord;
using rsdiag::DiagnosticEngine;
using rsdiag::DiagnosticReport;
using rsdiag::Json;
using rsdiag::LedgerEntry;
using rsdiag::Policy;

constexpr const char* kVersion = "1.0.0";

void print_usage(std::ostream& out) {
  out << "rsdiag " << kVersion << " - rejection-sampling batch diagnostics\n\n"
      << "Usage:\n"
      << "  rsdiag diagnose --batches FILE [--ledger FILE] [--config FILE]\n"
      << "                   [--out FILE] [--domain-min X] [--domain-max X]\n"
      << "                   [--confidence X] [--min-n N] [--no-clamp]\n"
      << "  rsdiag check    --batches FILE [--ledger FILE] [--out FILE] [options]\n"
      << "  rsdiag compare  --left REPORT --right REPORT [--out FILE]\n"
      << "  rsdiag synth    --out-dir DIR [--batches N] [--requested N]\n"
      << "                   [--accepted-cap N] [--seed N]\n"
      << "  rsdiag selftest\n\n"
      << "Input: JSON Lines (one batch object per line), a JSON array of batch\n"
      << "objects, or a wrapper object whose 'batches' member is an array. The\n"
      << "accepted_values array is consumed incrementally by the C++ reader.\n\n"
      << "Exit codes: 0 success, 1 check failed, 2 input/runtime error, 64 usage.\n";
}

struct Options {
  std::string command;
  std::string batches;
  std::string ledger;
  std::string config;
  std::string out;
  std::string left;
  std::string right;
  std::string out_dir;
  std::optional<double> domain_min;
  std::optional<double> domain_max;
  std::optional<double> confidence;
  std::optional<std::uint64_t> min_n;
  std::optional<std::uint64_t> synth_batches;
  std::optional<std::uint64_t> synth_requested;
  std::optional<std::uint64_t> synth_accepted_cap;
  std::optional<std::uint64_t> seed;
  bool no_clamp = false;
  bool pretty = false;
  bool quiet = false;
  bool require_ledger = false;
};

std::string require_value(int argc, char** argv, int& index, const std::string& option) {
  if (index + 1 >= argc) throw std::invalid_argument("missing value for " + option);
  return argv[++index];
}

std::uint64_t parse_u64(const std::string& text, const std::string& option) {
  std::size_t consumed = 0;
  unsigned long long value = 0;
  try {
    value = std::stoull(text, &consumed);
  } catch (...) {
    throw std::invalid_argument("invalid integer for " + option + ": " + text);
  }
  if (consumed != text.size()) {
    throw std::invalid_argument("invalid integer for " + option + ": " + text);
  }
  return static_cast<std::uint64_t>(value);
}

double parse_double(const std::string& text, const std::string& option) {
  std::size_t consumed = 0;
  double value = 0.0;
  try {
    value = std::stod(text, &consumed);
  } catch (...) {
    throw std::invalid_argument("invalid number for " + option + ": " + text);
  }
  if (consumed != text.size() || !std::isfinite(value)) {
    throw std::invalid_argument("invalid number for " + option + ": " + text);
  }
  return value;
}

Options parse_options(int argc, char** argv) {
  Options options;
  if (argc >= 2) options.command = argv[1];
  if (options.command.empty() || options.command == "-h" ||
      options.command == "--help" || options.command == "help") {
    options.command = "help";
    return options;
  }
  if (options.command == "--version" || options.command == "version") {
    options.command = "version";
    return options;
  }
  for (int i = 2; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--batches" || argument == "-b") {
      options.batches = require_value(argc, argv, i, argument);
    } else if (argument == "--ledger" || argument == "-l") {
      options.ledger = require_value(argc, argv, i, argument);
    } else if (argument == "--config" || argument == "-c") {
      options.config = require_value(argc, argv, i, argument);
    } else if (argument == "--out" || argument == "-o") {
      options.out = require_value(argc, argv, i, argument);
    } else if (argument == "--left") {
      options.left = require_value(argc, argv, i, argument);
    } else if (argument == "--right") {
      options.right = require_value(argc, argv, i, argument);
    } else if (argument == "--out-dir") {
      options.out_dir = require_value(argc, argv, i, argument);
    } else if (argument == "--domain-min") {
      options.domain_min = parse_double(require_value(argc, argv, i, argument), argument);
    } else if (argument == "--domain-max") {
      options.domain_max = parse_double(require_value(argc, argv, i, argument), argument);
    } else if (argument == "--confidence") {
      options.confidence = parse_double(require_value(argc, argv, i, argument), argument);
    } else if (argument == "--min-n") {
      options.min_n = parse_u64(require_value(argc, argv, i, argument), argument);
    } else if (argument == "--batches-count" || argument == "--batch-count") {
      options.synth_batches = parse_u64(require_value(argc, argv, i, argument), argument);
    } else if (argument == "--requested") {
      options.synth_requested = parse_u64(require_value(argc, argv, i, argument), argument);
    } else if (argument == "--accepted-cap") {
      options.synth_accepted_cap = parse_u64(require_value(argc, argv, i, argument), argument);
    } else if (argument == "--seed") {
      options.seed = parse_u64(require_value(argc, argv, i, argument), argument);
    } else if (argument == "--no-clamp") {
      options.no_clamp = true;
    } else if (argument == "--pretty") {
      options.pretty = true;
    } else if (argument == "--quiet") {
      options.quiet = true;
    } else if (argument == "--require-ledger") {
      options.require_ledger = true;
    } else if (argument == "-h" || argument == "--help") {
      options.command = "help";
      return options;
    } else if (!argument.empty() && argument.front() != '-' && options.batches.empty()) {
      options.batches = argument;
    } else {
      throw std::invalid_argument("unknown argument: " + argument);
    }
  }
  return options;
}

Policy make_policy(const Options& options) {
  Policy policy = rsdiag::load_policy_file(options.config);
  if (options.domain_min) policy.domain_min = *options.domain_min;
  if (options.domain_max) policy.domain_max = *options.domain_max;
  if (options.confidence) policy.confidence_level = *options.confidence;
  if (options.min_n) policy.min_citable_effective_n = *options.min_n;
  if (options.no_clamp) policy.clamp_interval_to_domain = false;
  return policy;
}

std::string batch_to_json_line(const BatchRecord& batch) {
  std::ostringstream out;
  out.precision(17);
  out << '{';
  out << "\"batch_id\":\"" << rsdiag::json_escape(batch.batch_id) << '"';
  out << ",\"subject_group\":\"" << rsdiag::json_escape(batch.subject_group) << '"';
  out << ",\"round\":" << batch.round;
  out << ",\"proposal_scale\":" << rsdiag::json_double(batch.proposal_scale);
  out << ",\"target_shape\":" << rsdiag::json_double(batch.target_shape);
  out << ",\"requested_samples\":" << batch.requested_samples;
  out << ",\"accepted_count\":" << batch.accepted_values.size();
  out << ",\"accepted_values\":[";
  for (std::size_t i = 0; i < batch.accepted_values.size(); ++i) {
    if (i) out << ',';
    out << rsdiag::json_double(batch.accepted_values[i]);
  }
  out << "]}";
  return out.str();
}

std::string ledger_to_json_line(const rsdiag::BatchDiagnostic& batch) {
  std::ostringstream out;
  out.precision(17);
  out << '{';
  out << "\"batch_id\":\"" << rsdiag::json_escape(batch.batch_id) << '"';
  out << ",\"subject_group\":\"" << rsdiag::json_escape(batch.subject_group) << '"';
  out << ",\"round\":" << batch.round;
  out << ",\"accepted_count\":" << batch.accepted_count;
  out << ",\"acceptance_rate\":" << rsdiag::json_double(batch.acceptance_rate);
  out << ",\"center\":";
  if (batch.has_center) out << rsdiag::json_double(batch.summary.center); else out << "null";
  out << ",\"interval_low\":";
  if (batch.has_interval) out << rsdiag::json_double(batch.summary.interval.low);
  else out << "null";
  out << ",\"interval_high\":";
  if (batch.has_interval) out << rsdiag::json_double(batch.summary.interval.high);
  else out << "null";
  out << ",\"effective_n\":" << batch.effective_n;
  out << ",\"citable\":" << (batch.citable ? "true" : "false");
  out << ",\"reason_category\":";
  if (batch.reason_code.empty()) out << "null"; else out << '"' << rsdiag::json_escape(batch.reason_code) << '"';
  out << ",\"special_case\":";
  if (batch.special_case.empty()) out << "null"; else out << '"' << rsdiag::json_escape(batch.special_case) << '"';
  out << '}';
  return out.str();
}

int run_diagnose(const Options& options, bool check_only) {
  if (options.batches.empty()) {
    throw std::invalid_argument("--batches is required");
  }
  const Policy policy = make_policy(options);
  std::vector<LedgerEntry> ledger;
  if (!options.ledger.empty()) ledger = rsdiag::load_ledger_file(options.ledger);

  DiagnosticEngine engine(policy, std::move(ledger));
  std::uint64_t seen = 0;
  rsdiag::stream_batches_file(options.batches, [&engine, &seen](BatchRecord&& batch) {
    ++seen;
    engine.add_batch(std::move(batch));
  });
  if (seen == 0) throw std::runtime_error("no batch records found in " + options.batches);

  const DiagnosticReport report = engine.finish();
  const std::string json = rsdiag::report_to_json(report, options.pretty);
  if (!options.out.empty()) {
    rsdiag::write_text_file(options.out, json + "\n");
  } else if (!options.quiet) {
    std::cout << json << '\n';
  }

  if (!options.quiet) {
    std::cerr << "batches=" << report.summary.batches_total
              << " citable=" << (report.summary.batches_total -
                                  report.summary.non_citable_batches)
              << " non_citable=" << report.summary.non_citable_batches
              << " zero_accept=" << report.summary.zero_accept_batches
              << " single_accept=" << report.summary.single_accept_batches
              << " degenerate=" << report.summary.degenerate_batches << '\n';
  }
  if (check_only) {
    if (options.require_ledger && !report.summary.ledger_checked) {
      std::cerr << "check failed: a ledger was required but not provided\n";
      return 1;
    }
    if (!report.summary.all_internal_checks_pass ||
        (report.summary.ledger_checked && !report.summary.all_ledger_checks_pass)) {
      return 1;
    }
  }
  return 0;
}

struct RunBatch {
  double rate = 0.0;
  bool citable = false;
  std::optional<double> center;
  std::optional<double> low;
  std::optional<double> high;
};

struct RunGroup {
  std::optional<double> center;
  int direction = 0;
};

struct RunReport {
  std::map<std::string, RunBatch> batches;
  std::map<std::string, RunGroup> groups;
  std::optional<double> overall_center;
};

std::optional<double> json_optional_number(const Json& object,
                                           std::initializer_list<std::string_view> keys) {
  for (const auto key : keys) {
    const Json* value = object.find(key);
    if (!value) continue;
    if (value->is_null()) return std::nullopt;
    if (value->is_number()) return value->as_double();
  }
  return std::nullopt;
}

std::string json_string(const Json& object, std::initializer_list<std::string_view> keys,
                        const std::string& fallback = {}) {
  for (const auto key : keys) {
    const Json* value = object.find(key);
    if (value && value->is_string()) return value->as_string();
  }
  return fallback;
}

RunReport load_run_report(const std::string& path) {
  const auto values = [&]() {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open report: " + path);
    rsdiag::JsonReader reader(input, path);
    std::vector<Json> out;
    while (!reader.at_end()) out.push_back(reader.read_value());
    return out;
  }();
  if (values.empty() || !values.front().is_object()) {
    throw std::runtime_error("report must be a JSON object: " + path);
  }
  const Json& root = values.front();
  RunReport run;
  if (const Json* overall = root.find("overall_estimate"); overall && overall->is_object()) {
    run.overall_center = json_optional_number(*overall, {"center"});
  }
  if (const Json* groups = root.find("groups"); groups && groups->is_array()) {
    for (const auto& group : groups->array()) {
      if (!group.is_object()) continue;
      const std::string name = json_string(group, {"subject_group"}, "ALL");
      RunGroup parsed;
      parsed.center = json_optional_number(group, {"center"});
      if (const Json* direction = group.find("direction"); direction && direction->is_number()) {
        parsed.direction = static_cast<int>(direction->as_int64());
      }
      run.groups[name] = parsed;
    }
  }
  const Json* batches = root.find("batches");
  if (!batches || !batches->is_array()) {
    throw std::runtime_error("report has no batches array: " + path);
  }
  for (const auto& batch : batches->array()) {
    if (!batch.is_object()) continue;
    const std::string id = json_string(batch, {"batch_id"});
    if (id.empty()) continue;
    RunBatch parsed;
    parsed.rate = json_optional_number(batch, {"acceptance_rate"}).value_or(0.0);
    if (const Json* citable = batch.find("citable"); citable && citable->is_bool()) {
      parsed.citable = citable->as_bool();
    }
    parsed.center = json_optional_number(batch, {"center"});
    parsed.low = json_optional_number(batch, {"interval_low"});
    parsed.high = json_optional_number(batch, {"interval_high"});
    run.batches[id] = parsed;
  }
  return run;
}

double relative_error(std::optional<double> left, std::optional<double> right) {
  if (!left && !right) return 0.0;
  if (!left || !right) return 1.0;
  const double denominator = std::abs(*left);
  if (denominator == 0.0) return std::abs(*left - *right);
  return std::abs(*left - *right) / denominator;
}

double rate_relative_error(double left, double right) {
  if (left == right) return 0.0;
  const double denominator = std::max(std::abs(left), 1e-300);
  return std::abs(left - right) / denominator;
}

int run_compare(const Options& options) {
  if (options.left.empty() || options.right.empty()) {
    throw std::invalid_argument("--left and --right are required");
  }
  const RunReport left = load_run_report(options.left);
  const RunReport right = load_run_report(options.right);

  std::uint64_t common = 0;
  std::uint64_t missing_left = 0;
  std::uint64_t missing_right = 0;
  std::uint64_t decision_flips = 0;
  double max_rate_error = 0.0;
  double max_center_error = 0.0;
  double max_interval_error = 0.0;
  for (const auto& [id, a] : left.batches) {
    const auto it = right.batches.find(id);
    if (it == right.batches.end()) {
      ++missing_right;
      continue;
    }
    ++common;
    const auto& b = it->second;
    max_rate_error = std::max(max_rate_error, rate_relative_error(a.rate, b.rate));
    if (a.citable != b.citable) ++decision_flips;
    max_center_error = std::max(max_center_error, relative_error(a.center, b.center));
    max_interval_error = std::max(
        max_interval_error,
        std::max(relative_error(a.low, b.low), relative_error(a.high, b.high)));
  }
  for (const auto& [id, a] : right.batches) {
    (void)a;
    if (left.batches.count(id) == 0) ++missing_left;
  }

  std::uint64_t group_common = 0;
  std::uint64_t group_missing = 0;
  std::uint64_t group_center_presence_mismatches = 0;
  std::uint64_t direction_flips = 0;
  double max_group_center_error = 0.0;
  for (const auto& [name, a] : left.groups) {
    const auto it = right.groups.find(name);
    if (it == right.groups.end()) {
      ++group_missing;
      continue;
    }
    ++group_common;
    if (a.center.has_value() != it->second.center.has_value()) {
      ++group_center_presence_mismatches;
    }
    max_group_center_error =
        std::max(max_group_center_error, relative_error(a.center, it->second.center));
    if (a.direction != 0 && it->second.direction != 0 &&
        a.direction != it->second.direction) {
      ++direction_flips;
    }
  }
  for (const auto& [name, b] : right.groups) {
    (void)b;
    if (left.groups.count(name) == 0) ++group_missing;
  }
  const double overall_error = relative_error(left.overall_center, right.overall_center);
  const bool batch_level_consistent =
      missing_left == 0 && missing_right == 0 && decision_flips == 0 &&
      max_rate_error <= 1e-9 && max_center_error <= 1e-6 &&
      max_interval_error <= 1e-6;
  const bool aggregate_consistent =
      group_missing == 0 && group_center_presence_mismatches == 0 &&
      direction_flips == 0 &&
      max_group_center_error <= 1e-6 && overall_error <= 1e-6;

  std::ostringstream out;
  out.precision(17);
  out << '{';
  out << "\"schema_version\":\"1.0\"";
  out << ",\"left\":\"" << rsdiag::json_escape(options.left) << '"';
  out << ",\"right\":\"" << rsdiag::json_escape(options.right) << '"';
  out << ",\"summary\":{";
  out << "\"common_batches\":" << common;
  out << ",\"missing_in_right\":" << missing_right;
  out << ",\"missing_in_left\":" << missing_left;
  out << ",\"citable_decision_flips\":" << decision_flips;
  out << ",\"max_acceptance_rate_relative_error\":"
      << rsdiag::json_double(max_rate_error);
  out << ",\"max_center_relative_error\":" << rsdiag::json_double(max_center_error);
  out << ",\"max_interval_endpoint_relative_error\":"
      << rsdiag::json_double(max_interval_error);
  out << ",\"common_groups\":" << group_common;
  out << ",\"missing_groups\":" << group_missing;
  out << ",\"group_center_presence_mismatches\":"
      << group_center_presence_mismatches;
  out << ",\"direction_flips\":" << direction_flips;
  out << ",\"max_group_center_relative_error\":"
      << rsdiag::json_double(max_group_center_error);
  out << ",\"overall_center_relative_error\":"
      << rsdiag::json_double(overall_error);
  out << ",\"batch_level_consistent\":"
      << (batch_level_consistent ? "true" : "false");
  out << ",\"aggregate_consistent\":"
      << (aggregate_consistent ? "true" : "false");
  out << ",\"split_consistent\":"
      << (aggregate_consistent ? "true" : "false");
  out << ",\"all_consistent\":"
      << ((batch_level_consistent && aggregate_consistent)
              ? "true"
              : "false");
  out << "}}";

  const std::string text = out.str();
  if (!options.out.empty()) rsdiag::write_text_file(options.out, text + "\n");
  if (!options.quiet) std::cout << text << '\n';
  return 0;
}

int run_synth(const Options& options) {
  if (options.out_dir.empty()) throw std::invalid_argument("--out-dir is required");
  const std::uint64_t batch_count = options.synth_batches.value_or(240);
  const std::uint64_t max_requested = options.synth_requested.value_or(200000);
  const std::uint64_t accepted_cap = options.synth_accepted_cap.value_or(6000);
  const std::uint64_t seed = options.seed.value_or(20261212);
  if (batch_count == 0) throw std::invalid_argument("--batches-count must be positive");
  if (max_requested < 2000) throw std::invalid_argument("--requested must be at least 2000");
  if (accepted_cap == 0) throw std::invalid_argument("--accepted-cap must be positive");

  std::filesystem::create_directories(options.out_dir);
  const std::string batches_path = options.out_dir + "/batches.ndjson";
  const std::string ledger_path = options.out_dir + "/ledger.jsonl";
  const std::string config_path = options.out_dir + "/config.json";

  Policy policy;
  policy.domain_min = 0.0;
  policy.domain_max = 120.0;
  DiagnosticEngine engine(policy);
  std::mt19937_64 rng(seed);
  std::uniform_int_distribution<int> group_dist(0, 7);
  std::uniform_int_distribution<int> round_dist(1, 4);
  std::uniform_int_distribution<std::uint64_t> requested_dist(2000, max_requested);
  std::lognormal_distribution<double> acceptance_dist(-7.2, 1.2);
  std::normal_distribution<double> threshold_dist(48.0, 9.0);
  std::uniform_real_distribution<double> unit(0.0, 1.0);

  std::ofstream batches(batches_path, std::ios::binary);
  if (!batches) throw std::runtime_error("cannot write " + batches_path);

  for (std::uint64_t index = 0; index < batch_count; ++index) {
    BatchRecord record;
    record.batch_id = "B" + std::to_string(index + 1);
    const int group_index = group_dist(rng);
    record.subject_group = "G" + std::to_string(group_index + 1);
    record.round = round_dist(rng);
    record.proposal_scale = 0.5 + 3.5 * unit(rng);
    record.target_shape = 1.0 + 8.0 * unit(rng);
    record.requested_samples = requested_dist(rng);
    const double acceptance = std::clamp(acceptance_dist(rng), 0.0, 0.75);
    std::uint64_t accepted = static_cast<std::uint64_t>(
        std::llround(acceptance * static_cast<double>(record.requested_samples)));
    accepted = std::min(accepted, accepted_cap);

    const bool zero_case = index % 97 == 11;
    const bool single_case = index % 131 == 12;
    const bool constant_case = index % 149 == 13;
    const bool narrow_case = index % 173 == 14;
    const bool endpoint_case = index % 191 == 15;
    if (zero_case) accepted = 0;
    if (single_case) accepted = 1;
    if (constant_case) accepted = std::max<std::uint64_t>(accepted, 24);
    if (narrow_case) accepted = std::max<std::uint64_t>(accepted, 28);

    const double group_mean = 48.0 + 2.0 * group_index;
    record.accepted_values.reserve(static_cast<std::size_t>(accepted));
    const double constant_value = std::clamp(group_mean + 1.25, 0.0, 120.0);
    for (std::uint64_t sample = 0; sample < accepted; ++sample) {
      double value = group_mean + threshold_dist(rng) - 48.0;
      if (constant_case) value = constant_value;
      if (narrow_case) {
        value = constant_value + (unit(rng) - 0.5) * 1e-10;
      }
      if (endpoint_case && sample == 0) value = 0.0;
      if (endpoint_case && accepted > 1 && sample == 1) value = 120.0;
      record.accepted_values.push_back(std::clamp(value, 0.0, 120.0));
    }

    batches << batch_to_json_line(record) << '\n';
    if (!batches) throw std::runtime_error("failed while writing " + batches_path);
    engine.add_batch(std::move(record));
  }
  batches.close();

  const DiagnosticReport report = engine.finish();
  std::ofstream ledger(ledger_path, std::ios::binary);
  if (!ledger) throw std::runtime_error("cannot write " + ledger_path);
  for (const auto& batch : report.batches) ledger << ledger_to_json_line(batch) << '\n';
  ledger.close();

  std::ofstream config(config_path, std::ios::binary);
  if (!config) throw std::runtime_error("cannot write " + config_path);
  config.precision(17);
  config << "{\n"
         << "  \"domain_min\": " << policy.domain_min << ",\n"
         << "  \"domain_max\": " << policy.domain_max << ",\n"
         << "  \"confidence_level\": " << policy.confidence_level << ",\n"
         << "  \"min_citable_effective_n\": " << policy.min_citable_effective_n << ",\n"
         << "  \"degenerate_absolute_tolerance\": "
         << policy.degenerate_absolute_tolerance << ",\n"
         << "  \"degenerate_relative_tolerance\": "
         << policy.degenerate_relative_tolerance << ",\n"
         << "  \"low_acceptance_rate_warning\": "
         << policy.low_acceptance_rate_warning << "\n"
         << "}\n";
  config.close();

  if (!options.quiet) {
    std::cout << "wrote " << batches_path << ", " << ledger_path << ", and "
              << config_path << " (" << batch_count << " batches)\n";
  }
  return 0;
}

int run_selftest() {
  Policy policy;
  policy.min_citable_effective_n = 20;
  BatchRecord zero;
  zero.batch_id = "zero";
  zero.subject_group = "G";
  zero.requested_samples = 1000;
  BatchRecord enough;
  enough.batch_id = "enough";
  enough.subject_group = "G";
  enough.requested_samples = 1000;
  for (int i = 0; i < 40; ++i) enough.accepted_values.push_back(40.0 + (i % 7));
  BatchRecord single;
  single.batch_id = "single";
  single.subject_group = "G";
  single.requested_samples = 1000;
  single.accepted_values = {41.0};
  BatchRecord degenerate;
  degenerate.batch_id = "degenerate";
  degenerate.subject_group = "G";
  degenerate.requested_samples = 1000;
  degenerate.accepted_values.assign(40, 50.0);

  DiagnosticEngine engine(policy);
  engine.add_batch(std::move(zero));
  engine.add_batch(std::move(enough));
  engine.add_batch(std::move(single));
  engine.add_batch(std::move(degenerate));
  const auto report = engine.finish();
  bool ok = report.summary.zero_accept_batches == 1 &&
            report.summary.single_accept_batches == 1 &&
            report.summary.degenerate_batches == 1 &&
            report.summary.non_citable_batches == 3 &&
            report.summary.non_citable_samples_in_primary_estimate == 0 &&
            report.summary.non_finite_metric_batches == 0 &&
            report.overall.included_sample_count == 40;
  if (!ok) {
    std::cerr << "selftest failed\n";
    return 1;
  }
  std::cout << "selftest passed\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const Options options = parse_options(argc, argv);
    if (options.command == "help") {
      print_usage(std::cout);
      return 0;
    }
    if (options.command == "version") {
      std::cout << kVersion << '\n';
      return 0;
    }
    if (options.command == "diagnose") return run_diagnose(options, false);
    if (options.command == "check") return run_diagnose(options, true);
    if (options.command == "compare") return run_compare(options);
    if (options.command == "synth") return run_synth(options);
    if (options.command == "selftest") return run_selftest();
    print_usage(std::cerr);
    return 64;
  } catch (const std::invalid_argument& error) {
    std::cerr << "error: " << error.what() << "\n\n";
    print_usage(std::cerr);
    return 64;
  } catch (const std::exception& error) {
    std::cerr << "error: " << error.what() << '\n';
    return 2;
  }
}
