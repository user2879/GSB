#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace soil {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// ---------------------------------------------------------------------------
// Minimal JSON value/parser.  The project deliberately has no third-party
// dependency; only the subset needed by the local ledger and reference files
// is implemented.
// ---------------------------------------------------------------------------
class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Json();
    explicit Json(bool value);
    explicit Json(double value);
    explicit Json(std::string value);

    static Json array();
    static Json object();
    static Json parse(const std::string& text, std::string* error = nullptr);

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool asBool(bool fallback = false) const;
    double asNumber(double fallback = kNaN) const;
    const std::string& asString() const;
    std::string scalarString() const;

    const std::vector<Json>& items() const { return array_; }
    std::vector<Json>& items() { return array_; }
    const std::vector<std::pair<std::string, Json>>& members() const { return object_; }
    std::vector<std::pair<std::string, Json>>& members() { return object_; }

    void push(Json value);
    void set(std::string key, Json value);
    const Json* find(const std::string& key) const;

    std::string dump(int indent = 0) const;

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::string string_;
    std::vector<Json> array_;
    std::vector<std::pair<std::string, Json>> object_;

    void dumpTo(std::string& out, int indent, int depth) const;
};

// ---------------------------------------------------------------------------
// Row/tabular input
// ---------------------------------------------------------------------------
struct FlatRow {
    std::string source_file;
    std::size_t source_line = 0;
    std::map<std::string, std::string> values;
    std::string original;
};

std::string normalize_key(const std::string& text);
std::string trim(const std::string& text);
std::string lower_ascii(std::string text);
std::optional<std::string> get_field(const FlatRow& row,
                                     std::initializer_list<const char*> aliases);
bool is_missing(const std::string& text);
bool parse_bool(const std::string& text, bool fallback = false);
bool parse_double(const std::string& text, double* result);
bool parse_int64(const std::string& text, std::int64_t* result);

std::vector<FlatRow> read_flat_rows(const std::filesystem::path& path);
std::vector<FlatRow> read_flat_rows(const std::vector<std::filesystem::path>& paths);

// ---------------------------------------------------------------------------
// Domain records and diagnostics
// ---------------------------------------------------------------------------
struct Config {
    std::vector<std::filesystem::path> input_paths;
    std::vector<std::filesystem::path> reference_paths;
    std::filesystem::path output_dir = "out";
    double quantile = 0.90;
    bool quantile_explicit = false;
    double confidence = 0.99;
    int bootstrap_replicates = 400;
    double range_min = 0.0;
    double range_max = 1000.0;
    bool range_max_explicit = false;
    std::int64_t repeat_override = 0;  // 0 means use ledger value
    double min_stability_high_n = 0.02;
    double min_stability_low_n = 0.05;
    std::size_t high_n_support = 500;
    double coverage_floor = 0.90;
    double coverage_drop_limit_pp = 3.0;
    double composition_limit = 0.015;
    double time_limit_a_s = 45.0;
    double rss_limit_a_mib = 192.0;
    double time_limit_b_s = 120.0;
    double rss_limit_b_mib = 384.0;
    double tight_time_threshold_s = 90.0;
    double tight_rss_limit_mib = 256.0;
    double repeat_time_ratio_limit = 6.0;
    double repeat_rss_ratio_limit = 2.0;
    std::uint64_t seed = 20261212ULL;
    std::string weight_mode = "auto";
    bool strict = false;
    bool verbose = true;
};

enum class WeightMode {
    AreaRepeat,
    AreaOnly,
    RepeatOnly,
    EqualPoint
};

std::string weight_mode_name(WeightMode mode);
std::optional<WeightMode> parse_weight_mode(const std::string& text);

struct SampleReport {
    std::string sample_id;
    std::string layer_id;
    double area_weight = 1.0;
    std::int64_t repeat_count = 1;
    double value = kNaN;
    bool explicit_out_of_range = false;
    bool explicit_invalid = false;
    bool explicit_duplicate = false;
    bool has_range_min = false;
    bool has_range_max = false;
    double range_min = 0.0;
    double range_max = 1000.0;
    bool missing_repeat = false;
    bool missing_weight = false;
    bool negative_weight_repaired = false;
    std::string source_file;
    std::size_t source_line = 0;
    std::string raw;
};

enum class Disposition {
    Included,
    IncludedZero,
    OutOfRangeExcluded,
    InvalidExcluded,
    DuplicateReportExcluded
};

std::string disposition_code(Disposition disposition);
std::string disposition_zh(Disposition disposition);

struct SampleGroup {
    struct ReportRef {
        std::string source_file;
        std::size_t source_line = 0;
        std::string sample_id;
        std::string layer_id;
    };
    SampleReport chosen;
    std::vector<ReportRef> reports;
    std::size_t report_count = 0;
    std::size_t duplicate_reports = 0;
    bool duplicate_conflict = false;
    Disposition disposition = Disposition::InvalidExcluded;
    std::string invalid_reason;
    bool accepted = false;
    bool out_of_range = false;
    bool zero_value = false;
};

struct PointValue {
    std::string sample_id;
    std::string layer_id;
    double value = 0.0;
    double area_weight = 1.0;
    std::int64_t repeat_count = 1;
    std::size_t source_line = 0;
    std::string source_file;
};

struct Interval {
    bool available = false;
    double lower = kNaN;
    double upper = kNaN;
    std::string status = "unavailable";
    std::string method;
};

struct LayerResult {
    std::string layer_id;
    std::size_t total_groups = 0;
    std::size_t accepted_points = 0;
    std::size_t invalid_points = 0;
    std::size_t out_of_range_points = 0;
    std::size_t duplicate_reports = 0;
    std::size_t zero_points = 0;
    bool all_zero_layer = false;
    double area_weight_total = 0.0;
    std::int64_t min_repeat_count = 0;
    std::int64_t max_repeat_count = 0;
    double quantile = kNaN;
    bool quantile_available = false;
    Interval interval;
    double repeat40_quantile = kNaN;
    double repeat400_quantile = kNaN;
    double repeat_relative_change = kNaN;
    double stability_limit = 0.05;
    bool stability_ok = false;
    Interval repeat40_interval;
    Interval repeat400_interval;
    bool repeat_intervals_overlap = false;
    bool repeat_intervals_disjoint = false;
    bool reference_available = false;
    std::string reference_layer_id;
    std::int64_t reference_repeat_count = 0;
    double reference_quantile = kNaN;
    double reference_lower = kNaN;
    double reference_upper = kNaN;
    bool reference_covered = false;
    bool coverage_evaluated = false;
    bool coverage_consistent = true;
    std::string coverage_status = "not_evaluated";
    std::string verdict = "needs_more_samples";
    std::string verdict_zh = "须补采样";
    std::string basis_category = "coverage_not_evaluated";
    std::size_t suggested_sample_count = 0;
    std::size_t suggested_additional_samples = 0;
    double composition_weight = 0.0;
    double normalized_composition_weight = 0.0;
    double contribution_to_overall = 0.0;
    std::string notes;
};

struct ReferenceRow {
    std::string source_file;
    std::size_t source_line = 0;
    std::string layer_id;
    std::int64_t repeat_count = 0;
    double probability = kNaN;
    double quantile = kNaN;
    double lower = kNaN;
    double upper = kNaN;
    bool has_covered_flag = false;
    bool covered_flag = false;
    std::size_t sample_count = 0;
    bool usable = true;
    std::string status;
};

struct QuantileSnapshot {
    std::string label;
    std::int64_t repeat_used = 0;
    double overall_quantile = kNaN;
    Interval overall_interval;
    std::vector<LayerResult> layers;
};

struct DiagnosticResult {
    Config config;
    WeightMode selected_mode = WeightMode::AreaRepeat;
    double selected_probability = 0.90;

    std::vector<SampleGroup> groups;
    std::vector<LayerResult> layers;
    QuantileSnapshot native_run;
    QuantileSnapshot repeat40_run;
    QuantileSnapshot repeat400_run;

    std::size_t rows_read = 0;
    std::size_t unique_sample_groups = 0;
    std::size_t accepted_points = 0;
    std::size_t included_zero_points = 0;
    std::size_t invalid_points = 0;
    std::size_t out_of_range_points = 0;
    std::size_t duplicate_reports_excluded = 0;
    std::size_t category_reconciliation = 0;
    bool disposition_reconciled = false;
    std::size_t silently_included_or_dropped = 0;

    double overall_quantile = kNaN;
    double overall_pooled_quantile = kNaN;
    Interval overall_interval;
    bool overall_quantile_available = false;
    bool overall_interval_available = false;
    double overall_composition_relative_deviation = 0.0;
    bool overall_composition_ok = true;
    bool overall_reference_available = false;
    double overall_reference_quantile = kNaN;
    bool overall_reference_covered = false;

    double anomaly_overall_before = kNaN;
    double anomaly_overall_after = kNaN;
    double anomaly_relative_change = kNaN;
    double anomaly_composed_before = kNaN;
    double anomaly_composed_after = kNaN;
    double anomaly_composed_relative_change = kNaN;
    std::size_t anomaly_out_of_range_reports = 0;
    std::size_t anomaly_out_of_range_unique_points = 0;
    std::size_t anomaly_all_zero_layers = 0;
    bool anomaly_sensitivity_reported = false;

    std::size_t referenced_layers = 0;
    std::size_t coverage_evaluated_layers = 0;
    std::size_t coverage_interval_evaluable_layers = 0;
    std::size_t coverage_unavailable_layers = 0;
    std::size_t covered_layers = 0;
    std::size_t uncovered_layers = 0;
    double coverage_rate = kNaN;
    double coverage_rate_all_referenced = kNaN;
    std::size_t coverage_decision_mismatch_layers = 0;
    bool coverage_floor_met = false;
    double coverage_drop_pp = kNaN;
    bool coverage_drop_ok = true;

    std::size_t stability_violation_layers = 0;
    std::size_t repeat_interval_disjoint_layers = 0;
    bool repeat_stability_ok = false;

    std::size_t unavailable_single_sample_layers = 0;
    std::size_t zero_layer_disposition_missing = 0;
    std::size_t anomaly_disposition_missing_layers = 0;
    std::size_t resample_list_size = 0;
    bool resample_list_matches_undercoverage = true;
    std::size_t composition_over_limit_combinations = 0;
    std::string accounting_decision = "needs_more_samples";
    std::string accounting_decision_zh = "须补采样";

    double elapsed_seconds = 0.0;
    long peak_rss_kib = 0;
    bool resource_combo_a = false;
    bool resource_combo_b = false;
    bool tight_resource_condition = true;
    double repeat_time_ratio = kNaN;
    double repeat_rss_ratio = kNaN;
    bool repeat_resource_ratios_ok = true;

    std::string input_summary;
    std::vector<std::string> warnings;
};

struct ReferenceSet {
    std::vector<ReferenceRow> rows;
    bool has_probability = false;
    double modal_probability = 0.90;
};

// Statistics
double weighted_quantile(std::vector<std::pair<double, double>> values,
                         double probability);
Interval layer_interval(const std::vector<PointValue>& points,
                        WeightMode mode,
                        double probability,
                        double confidence,
                        int bootstrap_replicates,
                        std::uint64_t seed,
                        double repeat_override,
                        std::string* method_detail = nullptr);
Interval combine_intervals(const std::vector<LayerResult>& layers,
                           std::size_t bootstrap_replicates,
                           double confidence,
                           std::uint64_t seed);

// Input assembly and diagnostics
void load_samples(const Config& config,
                  std::vector<SampleGroup>* groups,
                  std::size_t* rows_read,
                  std::vector<std::string>* warnings);
ReferenceSet load_references(const std::vector<std::filesystem::path>& paths,
                             std::vector<std::string>* warnings);
DiagnosticResult run_diagnostic(const Config& config,
                                const std::vector<SampleGroup>& groups,
                                std::size_t rows_read,
                                const ReferenceSet& references);

std::size_t suggested_sample_count(std::size_t current_n,
                                   double probability,
                                   double confidence);
double percentile_of_sorted(const std::vector<double>& sorted, double p);

// Output
bool write_outputs(const DiagnosticResult& result,
                   const std::vector<ReferenceRow>& reference_rows,
                   const std::string& command_line);

std::vector<std::filesystem::path> discover_inputs(const std::filesystem::path& root,
                                                   bool reference);
std::filesystem::path discover_output_dir(int argc, char** argv);

double elapsed_now_seconds();
long current_peak_rss_kib();

int run_self_tests(bool verbose);
void print_usage(const char* argv0);

}  // namespace soil
