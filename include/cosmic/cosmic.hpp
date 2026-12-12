#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cosmic {

constexpr int64_t kNsPerSecond = 1000000000LL;

struct ParsedTime {
    int64_t ns = 0;
    bool ok = false;
    bool fractional = false;
};

ParsedTime parse_time(std::string_view text);
std::string format_seconds(int64_t ns);
std::string format_interval_seconds(int64_t begin_ns, int64_t end_ns);
double relative_difference(double value, double reference);

std::string trim(std::string_view text);
std::string lower_ascii(std::string_view text);
std::string normalize_key(std::string_view text);
std::string json_escape(std::string_view text);
std::string csv_escape(std::string_view text);
std::vector<std::string> split_delimited(std::string_view line, char delimiter);
std::vector<std::pair<std::string, std::string>> parse_flat_json(std::string_view line);

enum class DelimitedMode { Delimited, JsonLines };

class TableReader {
public:
    explicit TableReader(const std::string& path);

    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }
    const std::vector<std::string>& header() const { return header_; }
    DelimitedMode mode() const { return mode_; }
    char delimiter() const { return delimiter_; }
    std::uint64_t line_number() const { return line_number_; }

    bool next(std::vector<std::string>& row);

private:
    bool init();
    bool parse_delimited_row(std::string_view line, std::vector<std::string>& row);
    bool parse_json_row(std::string_view line, std::vector<std::string>& row);

    std::ifstream input_;
    std::string path_;
    std::string error_;
    std::vector<std::string> header_;
    std::unordered_map<std::string, std::size_t> json_index_;
    DelimitedMode mode_ = DelimitedMode::Delimited;
    char delimiter_ = ',';
    std::uint64_t line_number_ = 0;
    std::string pending_line_;
    bool initialized_ = false;
    bool ok_ = false;
};

int find_column(const std::vector<std::string>& header,
                const std::vector<std::string>& aliases);

struct WindowInput {
    std::string id;
    std::string period;
    std::string raw_start;
    std::string raw_end;
    std::string raw_length;
    std::string raw_unit;
    std::string threshold;
    std::string weather;
    std::string quality;
    ParsedTime start;
    ParsedTime end;
    double declared_seconds = 0.0;
    double interval_seconds = 0.0;
    bool has_period = false;
    bool missing_flag = false;
    bool unit_known = true;
    bool unit_inconsistent = false;
    bool length_span_mismatch = false;
    bool embedded_unit = false;
};

enum class UnusableReason {
    None,
    MissingFlag,
    SubsecondTruncation,
    InvalidInterval,
    NoEffectiveExposure,
};

const char* unusable_reason_code(UnusableReason reason);
const char* isolation_reason_code(const std::string& reason);

struct WindowResult {
    std::string id;
    std::string period_id;
    std::string threshold;
    std::string weather;
    int64_t start_ns = 0;
    int64_t end_ns = 0;
    std::string raw_start;
    std::string raw_end;
    double interval_seconds = 0.0;
    double declared_seconds = 0.0;
    double effective_exposure_seconds = 0.0;
    std::uint64_t raw_events = 0;
    std::uint64_t rate_events = 0;
    std::uint64_t deadtime_events = 0;
    std::uint64_t extreme_energy_events = 0;
    double event_rate_hz = 0.0;
    double ci_low_hz = 0.0;
    double ci_high_hz = 0.0;
    double reference_rate_hz = 0.0;
    double reference_exposure_seconds = 0.0;
    double rate_relative_deviation = 0.0;
    double exposure_relative_deviation = 0.0;
    bool has_reference = false;
    bool usable = false;
    bool estimable = false;
    bool fully_covered = false;
    bool isolated = false;
    bool headline_eligible = false;
    bool unit_inconsistent = false;
    bool period_has_overlap = false;
    bool zero_event_window = false;
    bool one_event_window = false;
    UnusableReason unusable_reason = UnusableReason::None;
    std::string unusable_detail;
    std::string isolation_reason;
    std::string isolation_conclusion;
    std::string interpretation;
    std::string covered_by;
    std::string container_id;
    std::vector<std::pair<int64_t, int64_t>> remeasure_ranges;
};

struct OwnedSegment {
    int64_t start_ns = 0;
    int64_t end_ns = 0;
    std::size_t window_index = 0;
};

struct PeriodResult {
    std::string id;
    std::size_t input_windows = 0;
    std::size_t usable_windows = 0;
    std::size_t estimable_windows = 0;
    std::size_t zero_event_windows = 0;
    std::size_t one_event_windows = 0;
    std::size_t isolated_windows = 0;
    std::uint64_t rate_events = 0;
    std::uint64_t deadtime_events = 0;
    std::uint64_t membership_events = 0;
    double raw_interval_seconds = 0.0;
    double effective_exposure_seconds = 0.0;
    double merged_event_rate_hz = 0.0;
    double naive_overlap_rate_hz = 0.0;
    double ownership_effect_hz = 0.0;
    double exposure_effect_hz = 0.0;
    double detection_efficiency_residual_hz = 0.0;
    std::size_t overlap_pairs = 0;
    std::size_t overlap_segments = 0;
    std::size_t fully_covered_windows = 0;
    std::size_t mixed_unit_windows = 0;
    std::size_t unit_mismatch_windows = 0;
    bool has_overlap = false;
    bool has_unit_inconsistency = false;
    bool requires_note = false;
    std::string primary_driver;
    std::string explanation;
};

struct ReferenceEntry {
    double event_rate_hz = 0.0;
    double effective_exposure_seconds = 0.0;
    bool estimable = true;
};

struct Accounting {
    std::uint64_t input_events = 0;
    std::uint64_t parsed_events = 0;
    std::uint64_t malformed_events = 0;
    std::uint64_t assigned_events = 0;
    std::uint64_t assigned_usable_events = 0;
    std::uint64_t assigned_unavailable_events = 0;
    std::uint64_t deadtime_events = 0;
    std::uint64_t extreme_energy_events = 0;
    std::uint64_t missing_period_events = 0;
    std::uint64_t unassigned_events = 0;
    std::uint64_t period_fallback_events = 0;
    std::uint64_t counted_non_deadtime_events = 0;
    std::uint64_t duplicate_assignments = 0;
    std::uint64_t missing_assignments = 0;
};

struct ReferenceComparison {
    std::size_t reference_rows = 0;
    std::size_t estimable_windows = 0;
    std::size_t compared_windows = 0;
    std::size_t within_1pct = 0;
    std::size_t over_1pct = 0;
    std::size_t over_5pct = 0;
    std::size_t exposure_within_1pct = 0;
    std::size_t exposure_over_1pct = 0;
    std::size_t missing_reference = 0;
    double within_1pct_ratio = 0.0;
    double max_rate_relative_deviation = 0.0;
    double max_exposure_relative_deviation = 0.0;
    std::size_t ranking_compared = 0;
    std::size_t rank_mismatch = 0;
    bool passed = false;
};

struct Sensitivity {
    double raw_batch_rate_hz = 0.0;
    double headline_batch_rate_hz = 0.0;
    double max_relative_change_after_single_window_removal = 0.0;
    std::string most_sensitive_window;
    double raw_max_relative_change_after_single_window_removal = 0.0;
    std::string raw_most_sensitive_window;
    bool passed = false;
};

struct Performance {
    double elapsed_seconds = 0.0;
    double peak_rss_mib = 0.0;
    double events_per_second = 0.0;
    bool combo_a = false;
    bool combo_b = false;
    bool passed = false;
};

struct BusinessChecks {
    bool reference_comparison_pass = false;
    bool unique_assignment_pass = false;
    bool unavailable_excluded_pass = false;
    bool zero_one_event_explicit_pass = false;
    bool outlier_isolation_pass = false;
    bool rank_order_pass = false;
    bool remediation_complete_pass = false;
    bool period_notes_complete_pass = false;
    bool performance_pass = false;
    bool all_core_checks_pass = false;
};

struct Analysis {
    std::vector<WindowResult> windows;
    std::vector<PeriodResult> periods;
    std::unordered_map<std::string, ReferenceEntry> reference;
    Accounting accounting;
    ReferenceComparison comparison;
    Sensitivity sensitivity;
    Performance performance;
    BusinessChecks checks;
    std::map<std::string, std::uint64_t> unusable_counts;
    std::unordered_map<std::string, std::size_t> window_index;
    std::unordered_map<std::string, std::size_t> period_index;
    std::vector<std::vector<OwnedSegment>> owned_segments_by_period;
    std::vector<std::vector<int64_t>> event_times_by_period;
    std::string input_windows;
    std::string input_events;
    std::string input_reference;
    bool ok = true;
    std::string error;
};

struct RunOptions {
    std::string windows_path;
    std::string events_path;
    std::string reference_path;
    std::string output_dir = "out";
    bool quiet = false;
};

bool read_windows(const std::string& path, std::vector<WindowInput>& windows,
                  std::string& error);
bool read_reference(const std::string& path,
                    std::unordered_map<std::string, ReferenceEntry>& reference,
                    std::string& error);
Analysis analyze(const RunOptions& options);
void write_outputs(const Analysis& analysis, const std::string& output_dir,
                   std::string& error);

std::pair<double, double> poisson_rate_interval(std::uint64_t events,
                                                double exposure_seconds,
                                                double confidence = 0.95);

std::vector<OwnedSegment> compute_ownership(
    const std::vector<std::size_t>& window_indices,
    const std::vector<WindowResult>& windows,
    std::size_t& overlap_pairs,
    std::size_t& overlap_segments,
    std::vector<std::string>& errors);

bool contains_time(const std::vector<OwnedSegment>& segments, int64_t time_ns,
                   std::size_t& owner);

std::string discover_input(const std::string& explicit_path,
                           const std::vector<std::string>& names,
                           const std::vector<std::string>& directories);

} // namespace cosmic
