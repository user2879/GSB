#pragma once

#include <cstddef>
#include <iosfwd>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gage_rr {

struct Record {
    std::string study_id;
    std::string operator_id;
    std::string part_id;
    std::string repeat_id;
    double value = 0.0;
    std::size_t arrival_index = 0;
};

struct ParseResult {
    std::vector<Record> records;
    std::vector<std::string> warnings;
    std::size_t skipped_lines = 0;
};

// Parses the five business columns.  CSV, TSV, pipe, semicolon and whitespace
// text are accepted.  A header is detected automatically.  Column aliases are
// intentionally liberal so archived extracts can be replayed without an extra
// conversion step.
bool parse_records_file(const std::string& path, ParseResult& out, std::string& error);
bool parse_records_text(const std::string& text, ParseResult& out, std::string& error);

enum class GroupStatus {
    Normal,
    IndeterminateSingleRepeat,
    LowConfidenceConstant,
    RetestOutlier,
    Missing
};

const char* to_string(GroupStatus status);

enum class Stability {
    Final,
    Provisional
};

const char* to_string(Stability stability);

struct GroupResult {
    std::string study_id;
    std::string operator_id;
    std::string part_id;
    std::string group_id;

    GroupStatus status = GroupStatus::Missing;
    Stability stability = Stability::Final;
    bool observed = false;
    bool analyzable = false;
    bool release_allowed = false;

    std::size_t repeat_count = 0;
    std::size_t effective_repeat_count = 0;
    std::size_t outlier_repeat_count = 0;
    std::vector<std::string> outlier_repeat_ids;
    std::vector<double> outlier_values;
    std::vector<std::string> reason_categories;

    std::optional<double> mean;
    std::optional<double> repeatability;
    std::optional<double> reproducibility;
    std::optional<double> model_reproducibility;
    std::optional<double> part_group_reproducibility;
    std::optional<double> total_variation;
    std::optional<double> bias_from_part_center;
    std::optional<double> operator_effect;
    std::optional<double> interaction_effect;

    // Provisional estimates are deliberately kept away from the formal
    // conclusion fields so a prefix replay cannot silently publish an
    // unstable release decision.
    std::optional<double> provisional_repeatability;
    std::optional<double> provisional_reproducibility;
    std::optional<double> provisional_total_variation;
};

struct ReleaseAggregate {
    std::string operator_id;
    std::string part_id;
    std::string group_id;
    std::vector<std::string> study_ids;
    bool release_allowed = false;
    std::size_t occurrences = 0;
    std::size_t indeterminate_occurrences = 0;
    std::size_t low_confidence_occurrences = 0;
    std::size_t outlier_occurrences = 0;
    std::size_t missing_occurrences = 0;
    std::size_t total_outlier_repeats = 0;
    std::vector<std::string> reason_categories;
};

struct StudyResult {
    std::string study_id;
    std::size_t record_count = 0;
    std::size_t observed_group_count = 0;
    std::size_t expected_group_count = 0;
    std::size_t normal_group_count = 0;
    std::size_t indeterminate_group_count = 0;
    std::size_t low_confidence_group_count = 0;
    std::size_t retest_group_count = 0;
    std::size_t missing_group_count = 0;
    bool all_groups_indeterminate = false;
    bool overall_conclusion_available = false;
    std::vector<std::string> business_codes;
    std::vector<std::string> warnings;
    std::vector<GroupResult> groups;
    std::vector<std::string> retest_group_ids;
    std::vector<std::string> indeterminate_group_ids;
    std::vector<std::string> low_confidence_group_ids;

    std::optional<double> repeatability;
    std::optional<double> reproducibility;
    std::optional<double> between_group_variation;
    std::optional<double> part_variation;
    std::optional<double> interaction_variation;
    std::optional<double> grr;
    std::optional<double> total_variation;
    std::optional<double> observed_total_variation;
};

struct AnalysisOptions {
    bool finalize = true;
    bool infer_missing_cells = true;
    bool detect_outliers = true;
    // A prefix replay is allowed to expose provisional estimates, but never
    // formal conclusions for an open group or open part.
    bool prefix_mode = false;
    struct ReplayHints {
        std::unordered_map<std::string, std::size_t> final_part_last_arrival;
        std::unordered_map<std::string, std::unordered_set<std::string>>
            final_part_operators;
    };
    // Supplied by a replay driver that still has the complete file in memory.
    // Without these hints a non-final prefix publishes no formal group value.
    const ReplayHints* replay_hints = nullptr;
};

struct AnalysisResult {
    std::vector<StudyResult> studies;
    std::vector<ReleaseAggregate> release_summary;
    std::vector<std::string> warnings;
    std::size_t record_count = 0;
};

AnalysisResult analyze(const std::vector<Record>& records, const AnalysisOptions& options = {});

struct ReferenceEntry {
    std::string study_id;
    std::string operator_id;
    std::string part_id;
    std::optional<double> repeatability;
    std::optional<double> reproducibility;
    std::optional<double> total_variation;
    std::size_t line = 0;
};

struct ReferenceParseResult {
    std::vector<ReferenceEntry> entries;
    std::vector<std::string> warnings;
};

bool parse_reference_file(const std::string& path, ReferenceParseResult& out, std::string& error);
bool parse_reference_text(const std::string& text, ReferenceParseResult& out, std::string& error);

struct RelativeError {
    std::size_t compared = 0;
    double median_relative_error = 0.0;
    double p90_relative_error = 0.0;
    double max_relative_error = 0.0;
    bool pass_8_percent = false;
    bool pass_10_percent = false;
    bool pass_12_percent = false;
};

struct ReferenceComparison {
    bool archive_loaded = false;
    RelativeError study_total_variation;
    RelativeError group_total_variation;
    RelativeError group_repeatability;
    RelativeError group_reproducibility;
    std::vector<ReferenceEntry> unmatched_archive_entries;
    std::vector<std::string> warnings;
};

ReferenceComparison compare_with_reference(
    const AnalysisResult& result,
    const std::vector<ReferenceEntry>& reference);

struct JsonOptions {
    bool pretty = true;
    int precision = 12;
};

void write_json(const AnalysisResult& result,
                std::ostream& out,
                const ReferenceComparison* comparison = nullptr,
                const JsonOptions& options = {});

void write_csv(const AnalysisResult& result, std::ostream& out);

}  // namespace gage_rr
