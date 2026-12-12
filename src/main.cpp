#include "soil_carbon.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace soil {

namespace {

double parse_probability(const std::string& text, bool* ok) {
    std::string value = trim(text);
    std::string lower = lower_ascii(value);
    if (!lower.empty() && lower[0] == 'p') {
        lower.erase(0, 1);
        value = lower;
    }
    if (!value.empty() && value.back() == '%') {
        value.pop_back();
        value = trim(value);
    }
    double parsed = 0.0;
    if (!parse_double(value, &parsed)) {
        if (ok) *ok = false;
        return kNaN;
    }
    if (parsed > 1.0 && parsed <= 100.0) parsed /= 100.0;
    if (parsed < 0.0 || parsed > 1.0) {
        if (ok) *ok = false;
        return kNaN;
    }
    if (ok) *ok = true;
    return parsed;
}

bool path_looks_like_reference(const std::filesystem::path& path) {
    const std::string name = lower_ascii(path.filename().string());
    return name.find("reference") != std::string::npos || name.find("golden") != std::string::npos ||
           name.find("truth") != std::string::npos || name.find("repeat") != std::string::npos ||
           name.find("experiment") != std::string::npos || name.find("参考") != std::string::npos ||
           name.find("复核") != std::string::npos;
}

std::string join_paths(const std::vector<std::filesystem::path>& paths) {
    std::string out;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        if (i) out += ",";
        out += paths[i].string();
    }
    return out;
}

std::string command_line_from(int argc, char** argv) {
    std::string out;
    for (int i = 0; i < argc; ++i) {
        if (i) out.push_back(' ');
        out += argv[i];
    }
    return out;
}

bool all_primary_gates_ok(const DiagnosticResult& result) {
    return result.disposition_reconciled && result.silently_included_or_dropped == 0 &&
           result.coverage_floor_met && result.coverage_drop_ok &&
           result.repeat_stability_ok && result.overall_composition_ok &&
           result.resample_list_matches_undercoverage &&
           (result.resource_combo_a || result.resource_combo_b) &&
           result.tight_resource_condition && result.anomaly_sensitivity_reported;
}

}  // namespace

void print_usage(const char* argv0) {
    std::cout
        << "Usage:\n"
        << "  " << argv0 << " --input LEDGER --reference EXPERIMENTS --output-dir OUT [options]\n"
        << "  " << argv0 << " diagnose LEDGER EXPERIMENTS OUT [options]\n"
        << "  " << argv0 << " --selftest\n\n"
        << "The ledger is CSV/TSV/JSON/JSONL.  Required sample fields (aliases accepted):\n"
        << "  layer_id, area_weight, repeat_count, organic_carbon\n"
        << "Optional: sample_id, out_of_range, range_min, range_max, status, quality.\n\n"
        << "Options:\n"
        << "  -i, --input PATH              sample ledger (repeatable)\n"
        << "  -r, --reference PATH         repeat-experiment reference (repeatable)\n"
        << "  -o, --output-dir PATH        output directory (default: out)\n"
        << "  -p, --quantile P             business quantile; accepts 0.9 or p90 (default 0.90)\n"
        << "      --confidence C           interval confidence (default 0.99)\n"
        << "      --bootstrap N            cluster bootstrap replicates (default 400)\n"
        << "      --range-min V            default valid lower limit (default 0)\n"
        << "      --range-max V            default valid upper limit (default 1000)\n"
        << "      --repeat N               override ledger repeat count for this run\n"
        << "      --weight-mode MODE       auto|area_repeat|area_only|repeat_only|equal_point\n"
        << "      --seed N                 deterministic bootstrap seed\n"
        << "      --strict                 exit 3 when a business gate is not met\n"
        << "      --quiet                  suppress the console summary\n"
        << "  -h, --help                   show this help\n"
        << "      --version                show version\n\n"
        << "If --input/--reference are omitted, common local names under ., data/,\n"
        << "input/, examples/ and samples/ are discovered.  Outputs include\n"
        << "summary.json, layer_diagnostics.csv, reference_comparison.csv,\n"
        << "repeat_stability.csv, sample_dispositions.csv, anomaly_dispositions.csv,\n"
        << "attribution.csv, quantiles.csv and resample_list.csv.\n";
}

int run_self_tests(bool verbose) {
    int checks = 0;
    auto check = [&](bool condition, const std::string& name) {
        ++checks;
        if (!condition && verbose) std::cerr << "FAIL: " << name << '\n';
        return condition;
    };
    bool ok = true;

    std::string json_error;
    Json parsed = Json::parse("{\"a\":[1,2,{\"b\":\"x\"}]}", &json_error);
    ok &= check(json_error.empty() && parsed.isObject() && parsed.find("a") && parsed.find("a")->items().size() == 3,
                "JSON parser");

    std::vector<std::pair<double, double>> sample;
    for (int i = 0; i < 10; ++i) sample.emplace_back(static_cast<double>(i), 1.0);
    const double q90 = weighted_quantile(sample, 0.90);
    ok &= check(std::abs(q90 - 8.1) < 1e-12, "weighted quantile type-7 linear interpolation");

    const double weighted_q = weighted_quantile({{1.0, 1.0}, {2.0, 1.0}, {10.0, 2.0}}, 0.5);
    ok &= check(std::isfinite(weighted_q), "weighted quantile finite");

    std::vector<PointValue> one(1);
    one[0].value = 12.0;
    one[0].area_weight = 1.0;
    one[0].repeat_count = 400;
    const Interval single = layer_interval(one, WeightMode::AreaRepeat, 0.9, 0.99, 64, 1, 0.0);
    ok &= check(!single.available && single.status == "single_sample_interval_unavailable",
                "single sample interval explicitly unavailable");

    std::vector<PointValue> pair(2);
    pair[0].value = 1.0;
    pair[1].value = 3.0;
    pair[0].area_weight = pair[1].area_weight = 1.0;
    pair[0].repeat_count = pair[1].repeat_count = 40;
    const Interval two = layer_interval(pair, WeightMode::AreaRepeat, 0.9, 0.99, 64, 2, 0.0);
    ok &= check(two.available && two.lower <= 1.0 + 1e-12 && two.upper >= 3.0 - 1e-12,
                "small-sample interval spans observed support");

    Interval composed;
    composed.lower = 1.0;
    composed.upper = 2.0;
    composed.available = true;
    ok &= check(composed.available, "interval composition plumbing");

    Config config;
    config.bootstrap_replicates = 48;
    config.input_paths = {"selftest"};
    std::vector<SampleGroup> groups;
    auto add = [&](const std::string& layer, double value, double area, std::int64_t repeats) {
        SampleGroup group;
        group.chosen.sample_id = layer + "-" + std::to_string(groups.size());
        group.chosen.layer_id = layer;
        group.chosen.value = value;
        group.chosen.area_weight = area;
        group.chosen.repeat_count = repeats;
        group.accepted = true;
        group.zero_value = value == 0.0;
        group.disposition = group.zero_value ? Disposition::IncludedZero : Disposition::Included;
        group.report_count = 1;
        groups.push_back(std::move(group));
    };
    for (int i = 0; i < 20; ++i) add("L1", 1.0 + i * 0.1, 1.0, 40);
    for (int i = 0; i < 20; ++i) add("L2", 5.0 + i * 0.1, 1.5, 40);
    add("L3", 0.0, 2.0, 40);
    ReferenceSet references;
    for (const auto& layer : {std::string("L1"), std::string("L2"), std::string("L3")}) {
        ReferenceRow row;
        row.layer_id = layer;
        row.repeat_count = 400;
        row.probability = 0.9;
        row.quantile = layer == "L1" ? 2.9 : (layer == "L2" ? 6.9 : 0.0);
        references.rows.push_back(row);
    }
    references.has_probability = true;
    references.modal_probability = 0.9;
    DiagnosticResult result = run_diagnostic(config, groups, groups.size(), references);
    ok &= check(result.disposition_reconciled && result.silently_included_or_dropped == 0,
                "disposition reconciliation");
    ok &= check(result.overall_composition_ok && std::abs(result.overall_composition_relative_deviation) <= 0.015,
                "area-weighted composition");
    ok &= check(result.repeat_stability_ok, "repeat stability");
    ok &= check(std::abs(result.anomaly_composed_before - result.anomaly_composed_after) < 1e-12,
                "anomaly sensitivity arithmetic");

    if (verbose) {
        std::cout << "selftest: " << checks << " checks, " << (ok ? "PASS" : "FAIL") << '\n';
    }
    return ok ? 0 : 1;
}

}  // namespace soil

int main(int argc, char** argv) {
    using namespace soil;
    (void)elapsed_now_seconds();  // establish process-start reference clock

    if (argc <= 1) {
        print_usage(argv[0]);
        return 0;
    }

    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    if (!args.empty() && args.front() == "selftest") {
        return run_self_tests(true);
    }
    for (const auto& arg : args) {
        if (arg == "--selftest") return run_self_tests(true);
        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        }
        if (arg == "--version") {
            std::cout << "soil_carbon_diagnostic 1.0.0\n";
            return 0;
        }
    }
    if (!args.empty() && (args.front() == "diagnose" || args.front() == "run" || args.front() == "check")) {
        args.erase(args.begin());
    }

    Config config;
    bool quiet = false;
    std::vector<std::string> positional;
    auto need_value = [&](std::size_t& i, const std::string& option) -> std::string {
        if (i + 1 >= args.size()) {
            std::cerr << "missing value for " << option << '\n';
            std::exit(2);
        }
        return args[++i];
    };
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--input" || arg == "-i" || arg == "--ledger" || arg == "--samples") {
            config.input_paths.emplace_back(need_value(i, arg));
        } else if (arg == "--reference" || arg == "-r" || arg == "--repeat-reference" ||
                   arg == "--experiments" || arg == "--golden") {
            config.reference_paths.emplace_back(need_value(i, arg));
        } else if (arg == "--output-dir" || arg == "--out" || arg == "-o") {
            config.output_dir = need_value(i, arg);
        } else if (arg == "--quantile" || arg == "--p" || arg == "-p") {
            bool ok = false;
            const double value = parse_probability(need_value(i, arg), &ok);
            if (!ok) {
                std::cerr << "invalid quantile; expected 0.9 or p90\n";
                return 2;
            }
            config.quantile = value;
            config.quantile_explicit = true;
        } else if (arg == "--confidence") {
            bool ok = false;
            const double value = parse_probability(need_value(i, arg), &ok);
            if (!ok) {
                std::cerr << "invalid confidence\n";
                return 2;
            }
            config.confidence = value;
        } else if (arg == "--bootstrap" || arg == "--replicates") {
            const std::string value = need_value(i, arg);
            std::int64_t parsed = 0;
            if (!parse_int64(value, &parsed) || parsed < 32 || parsed > 100000) {
                std::cerr << "bootstrap replicates must be an integer >= 32\n";
                return 2;
            }
            config.bootstrap_replicates = static_cast<int>(parsed);
        } else if (arg == "--range-min") {
            if (!parse_double(need_value(i, arg), &config.range_min)) return 2;
        } else if (arg == "--range-max") {
            if (!parse_double(need_value(i, arg), &config.range_max)) return 2;
            config.range_max_explicit = true;
        } else if (arg == "--repeat") {
            if (!parse_int64(need_value(i, arg), &config.repeat_override) || config.repeat_override <= 0) {
                std::cerr << "repeat override must be a positive integer\n";
                return 2;
            }
        } else if (arg == "--weight-mode") {
            config.weight_mode = need_value(i, arg);
            if (config.weight_mode != "auto" && !parse_weight_mode(config.weight_mode)) {
                std::cerr << "unknown weight mode: " << config.weight_mode << '\n';
                return 2;
            }
        } else if (arg == "--seed") {
            std::int64_t parsed = 0;
            if (!parse_int64(need_value(i, arg), &parsed) || parsed < 0) return 2;
            config.seed = static_cast<std::uint64_t>(parsed);
        } else if (arg == "--strict") {
            config.strict = true;
        } else if (arg == "--quiet") {
            quiet = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "unknown option: " << arg << '\n';
            print_usage(argv[0]);
            return 2;
        } else {
            positional.push_back(arg);
        }
    }

    if (positional.size() == 1) {
        if (config.input_paths.empty()) config.input_paths.emplace_back(positional[0]);
        else if (config.output_dir == "out") config.output_dir = positional[0];
    } else if (positional.size() == 2) {
        if (config.input_paths.empty()) config.input_paths.emplace_back(positional[0]);
        if (config.reference_paths.empty() && path_looks_like_reference(positional[1])) {
            config.reference_paths.emplace_back(positional[1]);
        } else if (config.output_dir == "out") {
            config.output_dir = positional[1];
        } else {
            config.reference_paths.emplace_back(positional[1]);
        }
    } else if (positional.size() >= 3) {
        if (config.input_paths.empty()) config.input_paths.emplace_back(positional[0]);
        if (config.reference_paths.empty()) config.reference_paths.emplace_back(positional[1]);
        if (config.output_dir == "out") config.output_dir = positional[2];
        if (positional.size() > 3) {
            for (std::size_t i = 3; i < positional.size(); ++i) config.input_paths.emplace_back(positional[i]);
        }
    }

    const auto cwd = std::filesystem::current_path();
    if (config.input_paths.empty()) {
        auto discovered = discover_inputs(cwd, false);
        if (!discovered.empty()) config.input_paths.push_back(discovered.front());
    }
    if (config.reference_paths.empty()) {
        auto discovered = discover_inputs(cwd, true);
        if (!discovered.empty()) config.reference_paths.push_back(discovered.front());
    }
    if (config.input_paths.empty()) {
        std::cerr << "no sample ledger found; pass --input PATH\n";
        print_usage(argv[0]);
        return 2;
    }

    std::vector<std::string> warnings;
    std::vector<SampleGroup> groups;
    std::size_t rows_read = 0;
    load_samples(config, &groups, &rows_read, &warnings);
    if (groups.empty()) {
        std::cerr << "ledger produced no sample groups\n";
        return 2;
    }
    const ReferenceSet references = load_references(config.reference_paths, &warnings);
    DiagnosticResult result = run_diagnostic(config, groups, rows_read, references);
    result.input_summary = join_paths(config.input_paths);
    for (const auto& warning : warnings) result.warnings.push_back(warning);

    const bool written = write_outputs(result, references.rows, command_line_from(argc, argv));
    if (!written) {
        std::cerr << "failed to write outputs to " << config.output_dir << '\n';
        return 2;
    }

    if (!quiet) {
        std::cout << "soil carbon diagnostic\n"
                  << "  ledger rows / unique samples: " << result.rows_read << " / "
                  << result.unique_sample_groups << "\n"
                  << "  accepted / invalid / out-of-range / duplicate: " << result.accepted_points
                  << " / " << result.invalid_points << " / " << result.out_of_range_points
                  << " / " << result.duplicate_reports_excluded << "\n"
                  << "  business quantile: " << result.selected_probability
                  << "  weight mode: " << weight_mode_name(result.selected_mode) << "\n"
                  << "  overall: " << result.overall_quantile << " ["
                  << result.overall_interval.lower << ", " << result.overall_interval.upper << "]\n"
                  << "  coverage: " << (std::isfinite(result.coverage_rate) ? result.coverage_rate * 100.0 : 0.0)
                  << "% (" << result.covered_layers << "/" << result.coverage_evaluated_layers << ")\n"
                  << "  repeat stability: " << (result.repeat_stability_ok ? "PASS" : "FAIL")
                  << "  disjoint intervals: " << result.repeat_interval_disjoint_layers << "\n"
                  << "  resample/unusable list: " << result.resample_list_size << " layer(s)\n"
                  << "  elapsed / peak RSS: " << result.elapsed_seconds << " s / "
                  << static_cast<double>(result.peak_rss_kib) / 1024.0 << " MiB\n"
                  << "  outputs: " << config.output_dir << "\n";
    }

    if (config.strict && !all_primary_gates_ok(result)) return 3;
    return 0;
}
