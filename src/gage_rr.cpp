#include "gage_rr/gage_rr.hpp"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace gage_rr {
namespace {

using Numeric = long double;

std::string trim(const std::string& input) {
    std::size_t begin = 0;
    while (begin < input.size() &&
           std::isspace(static_cast<unsigned char>(input[begin]))) {
        ++begin;
    }
    std::size_t end = input.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(input[end - 1]))) {
        --end;
    }
    return input.substr(begin, end - begin);
}

std::string normalize_name(const std::string& input) {
    std::string result;
    result.reserve(input.size());
    for (char ch : input) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (uch >= 0x80) {
            result.push_back(ch);
        } else if (std::isalnum(uch)) {
            result.push_back(static_cast<char>(std::tolower(uch)));
        }
    }
    return result;
}

bool is_comment(const std::string& line) {
    return line.rfind("#", 0) == 0 || line.rfind("//", 0) == 0 ||
           line.rfind("%", 0) == 0;
}

bool parse_number(const std::string& token, double& value) {
    const std::string text = trim(token);
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    errno = 0;
    const double parsed = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0' || errno == ERANGE ||
        !std::isfinite(parsed)) {
        return false;
    }
    value = parsed;
    return true;
}

std::vector<std::string> split_quoted(const std::string& line, char delimiter) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
                field.push_back('"');
                ++i;
            } else {
                quoted = !quoted;
            }
        } else if (ch == delimiter && !quoted) {
            fields.push_back(trim(field));
            field.clear();
        } else {
            field.push_back(ch);
        }
    }
    fields.push_back(trim(field));
    return fields;
}

std::vector<std::string> split_whitespace(const std::string& line) {
    std::vector<std::string> fields;
    std::istringstream stream(line);
    std::string token;
    while (stream >> token) {
        fields.push_back(token);
    }
    return fields;
}

char detect_delimiter(const std::string& line) {
    std::size_t tab = 0;
    std::size_t comma = 0;
    std::size_t pipe = 0;
    std::size_t semicolon = 0;
    bool quoted = false;
    for (char ch : line) {
        if (ch == '"') {
            quoted = !quoted;
            continue;
        }
        if (quoted) {
            continue;
        }
        if (ch == '\t') {
            ++tab;
        } else if (ch == ',') {
            ++comma;
        } else if (ch == '|') {
            ++pipe;
        } else if (ch == ';') {
            ++semicolon;
        }
    }
    if (tab > 0 && tab >= comma && tab >= pipe && tab >= semicolon) {
        return '\t';
    }
    if (comma > 0 && comma >= pipe && comma >= semicolon) {
        return ',';
    }
    if (pipe > 0 && pipe >= semicolon) {
        return '|';
    }
    if (semicolon > 0) {
        return ';';
    }
    return '\0';
}

std::vector<std::string> split_fields(const std::string& line, char delimiter) {
    if (delimiter == '\0') {
        return split_whitespace(line);
    }
    return split_quoted(line, delimiter);
}

struct ColumnMap {
    int study = -1;
    int op = -1;
    int part = -1;
    int repeat = -1;
    int value = -1;
};

int find_column(const std::vector<std::string>& fields,
                const std::unordered_set<std::string>& aliases) {
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (aliases.count(normalize_name(fields[i])) != 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool parse_header(const std::vector<std::string>& fields, ColumnMap& map) {
    const std::unordered_set<std::string> study_aliases = {
        "study",      "studyid", "studyno", "studycode", "studynumber",
        "research",   "run",     "batch",   "研究编号", "研究号"};
    const std::unordered_set<std::string> op_aliases = {
        "operator",  "operatorid", "op",       "appraiser", "appraiserid",
        "inspector", "technician", "操作者",   "操作者标识", "检验员"};
    const std::unordered_set<std::string> part_aliases = {
        "part",        "partid",   "partno",    "workpiece", "workpieceid",
        "piece",       "sample",   "sampleid",  "item",      "工件", "工件编号",
        "零件",        "零件编号"};
    const std::unordered_set<std::string> repeat_aliases = {
        "repeat",       "repeatid",  "repeatno", "repeats", "trial",
        "trialno",      "sequence",  "seq",      "repetition", "重复",
        "重复序号",      "试次"};
    const std::unordered_set<std::string> value_aliases = {
        "value",      "measurement", "measured", "reading", "result",
        "observation", "y",         "measure",   "测量值", "数值"};

    const int study = find_column(fields, study_aliases);
    const int op = find_column(fields, op_aliases);
    const int part = find_column(fields, part_aliases);
    const int repeat = find_column(fields, repeat_aliases);
    const int value = find_column(fields, value_aliases);
    map = {study, op, part, repeat, value};
    return study >= 0 && op >= 0 && part >= 0 && repeat >= 0 && value >= 0;
}

bool looks_like_header(const std::vector<std::string>& fields) {
    ColumnMap map;
    return parse_header(fields, map);
}

bool build_record(const std::vector<std::string>& fields,
                  const ColumnMap& map,
                  Record& record) {
    const std::size_t required = static_cast<std::size_t>(
        std::max({map.study, map.op, map.part, map.repeat, map.value}));
    if (fields.size() <= required) {
        return false;
    }
    double value = 0.0;
    if (!parse_number(fields[static_cast<std::size_t>(map.value)], value)) {
        return false;
    }
    record.study_id = trim(fields[static_cast<std::size_t>(map.study)]);
    record.operator_id = trim(fields[static_cast<std::size_t>(map.op)]);
    record.part_id = trim(fields[static_cast<std::size_t>(map.part)]);
    record.repeat_id = trim(fields[static_cast<std::size_t>(map.repeat)]);
    record.value = value;
    return !record.study_id.empty() && !record.operator_id.empty() &&
           !record.part_id.empty();
}

bool parse_key_value_line(const std::string& line, Record& record) {
    std::vector<std::string> fields;
    if (line.find(';') != std::string::npos) {
        fields = split_quoted(line, ';');
    } else if (line.find('|') != std::string::npos) {
        fields = split_quoted(line, '|');
    } else {
        std::string normalized = line;
        std::replace(normalized.begin(), normalized.end(), '\t', ' ');
        fields = split_whitespace(normalized);
    }

    std::unordered_map<std::string, std::string> pairs;
    for (const std::string& field : fields) {
        const std::size_t eq = field.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        pairs[normalize_name(field.substr(0, eq))] = trim(field.substr(eq + 1));
    }
    auto take = [&pairs](std::initializer_list<const char*> names) -> std::string {
        for (const char* name : names) {
            auto it = pairs.find(name);
            if (it != pairs.end()) {
                return it->second;
            }
        }
        return {};
    };

    record.study_id = take({"study", "studyid", "studyno", "run", "batch"});
    record.operator_id = take({"operator", "operatorid", "op", "appraiser"});
    record.part_id = take({"part", "partid", "partno", "workpiece", "sample"});
    record.repeat_id = take({"repeat", "repeatid", "trial", "seq", "sequence"});
    const std::string value_text = take({"value", "measurement", "reading", "result", "y"});
    double value = 0.0;
    if (!parse_number(value_text, value)) {
        return false;
    }
    record.value = value;
    return !record.study_id.empty() && !record.operator_id.empty() &&
           !record.part_id.empty() && !record.repeat_id.empty();
}

std::string join_key(const std::string& first, const std::string& second) {
    return first + '\x1f' + second;
}

std::string make_group_id(const std::string& op, const std::string& part) {
    return op + "::" + part;
}

std::string format_group_id(const std::string& op, const std::string& part) {
    return make_group_id(op, part);
}

Numeric mean_of(const std::vector<Numeric>& values) {
    if (values.empty()) {
        return 0.0L;
    }
    return std::accumulate(values.begin(), values.end(), Numeric{0}) /
           static_cast<Numeric>(values.size());
}

Numeric sample_variance(const std::vector<Numeric>& values,
                        Numeric mean) {
    if (values.size() < 2) {
        return 0.0L;
    }
    Numeric sum = 0.0L;
    for (Numeric value : values) {
        const Numeric delta = value - mean;
        sum += delta * delta;
    }
    return sum / static_cast<Numeric>(values.size() - 1);
}

Numeric sample_variance(const std::vector<Numeric>& values) {
    return sample_variance(values, mean_of(values));
}

Numeric median_sorted(const std::vector<Numeric>& sorted) {
    if (sorted.empty()) {
        return 0.0L;
    }
    const std::size_t middle = sorted.size() / 2;
    if ((sorted.size() & 1U) != 0) {
        return sorted[middle];
    }
    return (sorted[middle - 1] + sorted[middle]) / 2.0L;
}

Numeric quantile_sorted(const std::vector<Numeric>& sorted, Numeric q) {
    if (sorted.empty()) {
        return 0.0L;
    }
    if (sorted.size() == 1) {
        return sorted.front();
    }
    const Numeric position = q * static_cast<Numeric>(sorted.size() - 1);
    const std::size_t lower = static_cast<std::size_t>(std::floor(position));
    const std::size_t upper = static_cast<std::size_t>(std::ceil(position));
    const Numeric fraction = position - static_cast<Numeric>(lower);
    return sorted[lower] * (1.0L - fraction) + sorted[upper] * fraction;
}

std::optional<double> optional_double(Numeric value) {
    if (!std::isfinite(static_cast<double>(value))) {
        return std::nullopt;
    }
    return static_cast<double>(value);
}

std::string sanitize_float(double value) {
    if (!std::isfinite(value)) {
        return "null";
    }
    if (std::fabs(value) < 5e-15) {
        value = 0.0;
    }
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::setprecision(12) << value;
    std::string result = stream.str();
    const std::size_t exponent = result.find_first_of("eE");
    if (exponent != std::string::npos) {
        result[exponent] = 'e';
        std::size_t sign = exponent + 1;
        if (result[sign] == '+') {
            result.erase(sign, 1);
        }
    }
    return result;
}

}  // namespace

bool parse_records_text(const std::string& text, ParseResult& out, std::string& error) {
    out = ParseResult{};
    error.clear();
    std::istringstream stream(text);
    std::string line;
    std::size_t line_number = 0;
    char delimiter = '\0';
    bool delimiter_known = false;
    ColumnMap columns;
    bool header_known = false;
    bool header_found = false;

    while (std::getline(stream, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string stripped = trim(line);
        if (stripped.empty() || is_comment(stripped)) {
            continue;
        }

        if (!delimiter_known) {
            delimiter = detect_delimiter(stripped);
            delimiter_known = true;
        }
        std::vector<std::string> fields = split_fields(stripped, delimiter);

        if (!header_known) {
            header_known = true;
            if (looks_like_header(fields)) {
                parse_header(fields, columns);
                header_found = true;
                continue;
            }
            if (fields.size() >= 5) {
                columns = {0, 1, 2, 3, 4};
            }
        }

        Record record;
        bool ok = false;
        if (header_found) {
            ok = build_record(fields, columns, record);
        } else if (stripped.find('=') != std::string::npos &&
                   parse_key_value_line(stripped, record)) {
            ok = true;
        } else {
            if (columns.value < 0) {
                columns = {0, 1, 2, 3, 4};
            }
            ok = build_record(fields, columns, record);
        }

        if (!ok) {
            ++out.skipped_lines;
            out.warnings.push_back("line " + std::to_string(line_number) +
                                   ": skipped malformed record");
            continue;
        }
        record.arrival_index = out.records.size();
        out.records.push_back(std::move(record));
    }

    if (out.records.empty()) {
        error = "no valid measurement records found";
        return false;
    }
    return true;
}

bool parse_records_file(const std::string& path, ParseResult& out, std::string& error) {
    if (path == "-") {
        std::ostringstream buffer;
        buffer << std::cin.rdbuf();
        return parse_records_text(buffer.str(), out, error);
    }
    std::ifstream input(path);
    if (!input) {
        error = "cannot open measurement file: " + path;
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return parse_records_text(buffer.str(), out, error);
}

namespace {

struct WorkGroup {
    GroupResult result;
    std::vector<std::size_t> record_indices;
    std::vector<Numeric> values;
    std::vector<bool> outlier_flags;
    std::size_t operator_index = 0;
    std::size_t part_index = 0;
    Numeric mean = 0.0L;
    Numeric median = 0.0L;
    Numeric location = 0.0L;
    Numeric within_variance = 0.0L;
    Numeric robust_within_variance = 0.0L;
    bool constant = false;
    bool included_in_model = false;
};

struct WorkStudy {
    StudyResult result;
    std::vector<std::size_t> record_indices;
    std::vector<std::string> operators;
    std::vector<std::string> parts;
    std::unordered_map<std::string, std::size_t> operator_index;
    std::unordered_map<std::string, std::size_t> part_index;
    std::vector<WorkGroup> groups;
};

std::string to_reason(GroupStatus status) {
    switch (status) {
        case GroupStatus::Normal:
            return "NORMAL";
        case GroupStatus::IndeterminateSingleRepeat:
            return "SINGLE_REPEAT";
        case GroupStatus::LowConfidenceConstant:
            return "ZERO_WITHIN_VARIATION";
        case GroupStatus::RetestOutlier:
            return "OUTLIER_REPEAT";
        case GroupStatus::Missing:
            return "OPERATOR_PART_MISSING";
    }
    return "UNKNOWN";
}

void add_reason(GroupResult& group, const std::string& reason) {
    if (std::find(group.reason_categories.begin(), group.reason_categories.end(),
                  reason) == group.reason_categories.end()) {
        group.reason_categories.push_back(reason);
    }
}

Numeric tolerance_for(const std::vector<Numeric>& values) {
    Numeric max_abs = 1.0L;
    for (Numeric value : values) {
        max_abs = std::max(max_abs, std::fabs(value));
    }
    return std::max<Numeric>(1e-12L, 2e-12L * max_abs);
}

bool all_values_constant(const std::vector<Numeric>& values) {
    if (values.size() < 2) {
        return false;
    }
    const auto [minimum, maximum] =
        std::minmax_element(values.begin(), values.end());
    return *maximum - *minimum <= tolerance_for(values);
}

Numeric raw_within_variance(const std::vector<Numeric>& values, Numeric mean) {
    if (values.size() < 2) {
        return 0.0L;
    }
    return sample_variance(values, mean);
}

std::vector<bool> find_high_outliers(const std::vector<Numeric>& values,
                                     Numeric support_scale,
                                     bool enabled) {
    std::vector<bool> flags(values.size(), false);
    if (!enabled || values.size() < 2 || all_values_constant(values)) {
        return flags;
    }

    std::vector<Numeric> sorted = values;
    std::sort(sorted.begin(), sorted.end());
    const Numeric median = median_sorted(sorted);
    std::vector<Numeric> deviations;
    deviations.reserve(sorted.size());
    for (Numeric value : sorted) {
        deviations.push_back(std::fabs(value - median));
    }
    std::sort(deviations.begin(), deviations.end());
    const Numeric mad = median_sorted(deviations);
    const Numeric robust_sigma = 1.4826L * mad;
    const Numeric tolerance = tolerance_for(values);

    std::vector<std::size_t> candidates;
    if (values.size() == 2 && support_scale > tolerance) {
        const std::size_t high_index = values[0] >= values[1] ? 0 : 1;
        if (values[high_index] - median > 6.0L * support_scale) {
            candidates.push_back(high_index);
        }
    }
    if (mad > tolerance && robust_sigma > 0.0L) {
        for (std::size_t i = 0; i < values.size(); ++i) {
            const Numeric delta = values[i] - median;
            if (delta > 0.0L && 0.67448975L * delta / mad > 3.5L) {
                candidates.push_back(i);
            }
        }
    }

    if (sorted.size() >= 4) {
        const Numeric q1 = quantile_sorted(sorted, 0.25L);
        const Numeric q3 = quantile_sorted(sorted, 0.75L);
        const Numeric iqr = q3 - q1;
        if (iqr > tolerance) {
            const Numeric high_fence = q3 + 3.0L * iqr;
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (values[i] > high_fence &&
                    std::find(candidates.begin(), candidates.end(), i) ==
                        candidates.end()) {
                    candidates.push_back(i);
                }
            }
        }
    }

    // A degenerate MAD occurs when the repeated values are identical except
    // for a rare spike.  In both the degenerate and non-degenerate case the
    // spike must clear a physical separation derived from the other cells of
    // the same workpiece.  Small-sample modified-z tests alone otherwise label
    // ordinary Gaussian tails as outliers far too often.
    const Numeric separation_basis =
        values.size() == 2
            ? std::min(values[0], values[1])
            : median;
    const Numeric separation = std::max<Numeric>(
        {6.0L * std::max<Numeric>(support_scale, 1e-15L),
         1.5L * std::fabs(separation_basis), 10.0L * tolerance});
    if (mad <= tolerance) {
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (values[i] - median > separation &&
                std::find(candidates.begin(), candidates.end(), i) ==
                    candidates.end()) {
                candidates.push_back(i);
            }
        }
    }
    candidates.erase(
        std::remove_if(candidates.begin(), candidates.end(),
                       [&values, median, separation](std::size_t index) {
                           return values[index] - median <= separation;
                       }),
        candidates.end());

    std::sort(candidates.begin(), candidates.end(), [&values](std::size_t a,
                                                              std::size_t b) {
        if (values[a] != values[b]) {
            return values[a] > values[b];
        }
        return a < b;
    });

    const std::size_t max_flags = std::max<std::size_t>(1, values.size() / 3);
    const std::size_t allowed =
        std::min(max_flags, values.size() > 1 ? values.size() - 1 : 0);
    if (candidates.size() > allowed) {
        candidates.resize(allowed);
    }
    for (std::size_t index : candidates) {
        flags[index] = true;
    }
    return flags;
}

void initialize_group(WorkGroup& group,
                      const std::vector<Record>& records,
                      const std::string& study_id,
                      bool detect_outliers,
                      Numeric support_scale) {
    group.result.study_id = study_id;
    group.result.group_id =
        make_group_id(group.result.operator_id, group.result.part_id);
    group.result.repeat_count = group.record_indices.size();
    group.result.observed = !group.record_indices.empty();

    if (group.record_indices.empty()) {
        group.result.status = GroupStatus::Missing;
        group.result.release_allowed = false;
        add_reason(group.result, to_reason(GroupStatus::Missing));
        return;
    }

    for (std::size_t record_index : group.record_indices) {
        group.values.push_back(static_cast<Numeric>(records[record_index].value));
    }

    if (group.values.size() == 1) {
        group.mean = group.values.front();
        group.median = group.mean;
        group.location = group.mean;
        group.result.mean = optional_double(group.mean);
        group.result.status = GroupStatus::IndeterminateSingleRepeat;
        group.result.release_allowed = false;
        group.result.effective_repeat_count = 1;
        add_reason(group.result, to_reason(group.result.status));
        return;
    }

    group.constant = all_values_constant(group.values);
    group.mean = mean_of(group.values);
    std::vector<Numeric> sorted = group.values;
    std::sort(sorted.begin(), sorted.end());
    group.median = median_sorted(sorted);
    group.result.mean = optional_double(group.mean);

    if (group.constant) {
        group.location = group.mean;
        group.result.status = GroupStatus::LowConfidenceConstant;
        group.result.release_allowed = false;
        group.result.effective_repeat_count = group.values.size();
        add_reason(group.result, to_reason(group.result.status));
        return;
    }

    group.within_variance = raw_within_variance(group.values, group.mean);
    group.outlier_flags =
        find_high_outliers(group.values, support_scale, detect_outliers);

    std::vector<Numeric> good_values;
    for (std::size_t i = 0; i < group.values.size(); ++i) {
        if (!group.outlier_flags[i]) {
            good_values.push_back(group.values[i]);
        } else {
            group.result.outlier_repeat_ids.push_back(
                records[group.record_indices[i]].repeat_id);
            group.result.outlier_values.push_back(
                records[group.record_indices[i]].value);
        }
    }
    group.result.outlier_repeat_count = group.result.outlier_repeat_ids.size();
    group.result.effective_repeat_count = good_values.size();

    if (!group.result.outlier_repeat_ids.empty()) {
        group.result.status = GroupStatus::RetestOutlier;
        group.result.release_allowed = false;
        add_reason(group.result, to_reason(group.result.status));
        if (good_values.size() < 2) {
            add_reason(group.result, "INSUFFICIENT_REMAINING_REPEATS");
        }
        group.location = median_sorted(good_values);
    } else {
        group.result.status = GroupStatus::Normal;
        group.location = group.mean;
    }

    if (good_values.size() >= 2 && !all_values_constant(good_values)) {
        group.robust_within_variance = sample_variance(good_values);
        group.result.repeatability =
            optional_double(std::sqrt(group.robust_within_variance));
    }
}

Numeric weighted_mean_value(const std::vector<Numeric>& values,
                            const std::vector<Numeric>& weights) {
    Numeric numerator = 0.0L;
    Numeric denominator = 0.0L;
    for (std::size_t i = 0; i < values.size(); ++i) {
        numerator += values[i] * weights[i];
        denominator += weights[i];
    }
    if (denominator <= 0.0L) {
        return 0.0L;
    }
    return numerator / denominator;
}

Numeric weighted_sample_variance(const std::vector<Numeric>& values,
                                 const std::vector<Numeric>& weights) {
    if (values.size() < 2) {
        return 0.0L;
    }
    const Numeric total_weight =
        std::accumulate(weights.begin(), weights.end(), Numeric{0});
    if (total_weight <= 0.0L) {
        return 0.0L;
    }
    const Numeric mean = weighted_mean_value(values, weights);
    Numeric numerator = 0.0L;
    Numeric square_sum = 0.0L;
    for (std::size_t i = 0; i < values.size(); ++i) {
        const Numeric delta = values[i] - mean;
        numerator += weights[i] * delta * delta;
        square_sum += weights[i] * weights[i];
    }
    const Numeric denominator = total_weight - square_sum / total_weight;
    if (denominator <= 1e-18L) {
        return 0.0L;
    }
    return numerator / denominator;
}

void fit_additive_effects(WorkStudy& study,
                          std::vector<Numeric>& operator_effects,
                          std::vector<Numeric>& part_effects,
                          std::vector<Numeric>& residuals,
                          std::vector<Numeric>& cell_weights,
                          std::vector<Numeric>& cell_noise_variance) {
    const std::size_t operator_count = study.operators.size();
    const std::size_t part_count = study.parts.size();
    const std::size_t group_count = study.groups.size();
    operator_effects.assign(operator_count, 0.0L);
    part_effects.assign(part_count, 0.0L);
    residuals.assign(group_count, 0.0L);
    cell_weights.assign(group_count, 0.0L);
    cell_noise_variance.assign(group_count, 0.0L);

    Numeric pooled = 0.0L;
    Numeric pooled_degrees = 0.0L;
    for (const WorkGroup& group : study.groups) {
        if (!group.included_in_model) {
            continue;
        }
        if (group.result.effective_repeat_count >= 2 &&
            group.robust_within_variance > 0.0L) {
            const Numeric degrees =
                static_cast<Numeric>(group.result.effective_repeat_count - 1);
            pooled += degrees * group.robust_within_variance;
            pooled_degrees += degrees;
        }
    }
    const Numeric pooled_variance =
        pooled_degrees > 0.0L ? pooled / pooled_degrees : 0.0L;

    std::vector<Numeric> part_weight(part_count, 0.0L);
    std::vector<Numeric> part_weighted_value(part_count, 0.0L);
    for (std::size_t g = 0; g < group_count; ++g) {
        const WorkGroup& group = study.groups[g];
        if (!group.included_in_model) {
            continue;
        }
        const Numeric weight = static_cast<Numeric>(
            std::max<std::size_t>(1, group.result.effective_repeat_count));
        cell_weights[g] = weight;
        part_weight[group.part_index] += weight;
        part_weighted_value[group.part_index] += weight * group.location;
        const Numeric within_variance =
            group.robust_within_variance > 0.0L ? group.robust_within_variance
                                                : pooled_variance;
        cell_noise_variance[g] = within_variance / weight;
    }
    for (std::size_t p = 0; p < part_count; ++p) {
        if (part_weight[p] > 0.0L) {
            part_effects[p] = part_weighted_value[p] / part_weight[p];
        }
    }

    for (std::size_t iteration = 0; iteration < 200; ++iteration) {
        std::vector<Numeric> op_weight(operator_count, 0.0L);
        std::vector<Numeric> op_weighted_value(operator_count, 0.0L);
        for (std::size_t g = 0; g < group_count; ++g) {
            const WorkGroup& group = study.groups[g];
            if (!group.included_in_model) {
                continue;
            }
            const Numeric weight = cell_weights[g];
            op_weight[group.operator_index] += weight;
            op_weighted_value[group.operator_index] +=
                weight * (group.location - part_effects[group.part_index]);
        }
        for (std::size_t o = 0; o < operator_count; ++o) {
            if (op_weight[o] > 0.0L) {
                operator_effects[o] = op_weighted_value[o] / op_weight[o];
            }
        }
        const Numeric operator_center =
            weighted_mean_value(operator_effects, op_weight);
        for (Numeric& effect : operator_effects) {
            effect -= operator_center;
        }

        std::vector<Numeric> new_part_weight(part_count, 0.0L);
        std::vector<Numeric> new_part_value(part_count, 0.0L);
        for (std::size_t g = 0; g < group_count; ++g) {
            const WorkGroup& group = study.groups[g];
            if (!group.included_in_model) {
                continue;
            }
            const Numeric weight = cell_weights[g];
            new_part_weight[group.part_index] += weight;
            new_part_value[group.part_index] +=
                weight * (group.location - operator_effects[group.operator_index]);
        }
        Numeric largest_change = 0.0L;
        for (std::size_t p = 0; p < part_count; ++p) {
            if (new_part_weight[p] <= 0.0L) {
                continue;
            }
            const Numeric next = new_part_value[p] / new_part_weight[p];
            largest_change = std::max(largest_change,
                                      std::fabs(next - part_effects[p]));
            part_effects[p] = next;
        }
        if (largest_change < 1e-13L) {
            break;
        }
    }

    for (std::size_t g = 0; g < group_count; ++g) {
        const WorkGroup& group = study.groups[g];
        if (!group.included_in_model) {
            continue;
        }
        residuals[g] = group.location - part_effects[group.part_index] -
                       operator_effects[group.operator_index];
    }
}

void finalize_study(WorkStudy& study,
                    const std::vector<Record>& records,
                    const AnalysisOptions& options) {
    StudyResult& result = study.result;
    result.observed_group_count = 0;
    result.normal_group_count = 0;
    result.indeterminate_group_count = 0;
    result.low_confidence_group_count = 0;
    result.retest_group_count = 0;
    result.missing_group_count = 0;
    result.retest_group_ids.clear();
    result.indeterminate_group_ids.clear();
    result.low_confidence_group_ids.clear();

    for (const WorkGroup& group : study.groups) {
        if (group.result.observed) {
            ++result.observed_group_count;
        }
        switch (group.result.status) {
            case GroupStatus::Normal:
                ++result.normal_group_count;
                break;
            case GroupStatus::IndeterminateSingleRepeat:
                ++result.indeterminate_group_count;
                result.indeterminate_group_ids.push_back(group.result.group_id);
                break;
            case GroupStatus::LowConfidenceConstant:
                ++result.low_confidence_group_count;
                result.low_confidence_group_ids.push_back(group.result.group_id);
                break;
            case GroupStatus::RetestOutlier:
                ++result.retest_group_count;
                break;
            case GroupStatus::Missing:
                ++result.missing_group_count;
                break;
        }
    }
    result.expected_group_count = study.groups.size();

    result.all_groups_indeterminate =
        result.normal_group_count == 0 && result.retest_group_count == 0 &&
        (result.indeterminate_group_count + result.low_confidence_group_count) >
            0;
    if (result.all_groups_indeterminate) {
        result.business_codes.push_back("E_INDETERMINATE");
    }
    if (result.missing_group_count > 0) {
        result.business_codes.push_back("E_OPERATOR_PART_MISSING");
    }
    if (result.retest_group_count > 0) {
        result.business_codes.push_back("E_RETEST_REQUIRED");
    }

    // Prefix replay: only a group whose part is definitely closed may expose a
    // formal numeric conclusion.  This makes the formal conclusion fields
    // monotone in the sense required by the replay acceptance criterion.
    bool any_provisional = false;
    if (options.prefix_mode && !options.finalize) {
        std::unordered_map<std::string, std::unordered_set<std::string>>
            prefix_part_operators;
        for (std::size_t record_index : study.record_indices) {
            const Record& record = records[record_index];
            prefix_part_operators[record.part_id].insert(record.operator_id);
        }
        std::unordered_set<std::size_t> closed_parts;
        if (options.replay_hints != nullptr) {
            for (const auto& entry : study.part_index) {
                const std::string part_key =
                    study.result.study_id + '\x1f' + entry.first;
                auto last_it = options.replay_hints->final_part_last_arrival.find(
                    part_key);
                auto operators_it =
                    options.replay_hints->final_part_operators.find(part_key);
                if (last_it ==
                        options.replay_hints->final_part_last_arrival.end() ||
                    operators_it ==
                        options.replay_hints->final_part_operators.end()) {
                    continue;
                }
                // The full file says this is the part's final row.  It is safe
                // only when every operator that ever measures this part in the
                // full file has already appeared in the prefix.
                const bool part_finished = last_it->second < records.size();
                bool all_part_operators_seen = true;
                for (const std::string& operator_id : operators_it->second) {
                    if (prefix_part_operators[entry.first].count(operator_id) ==
                        0) {
                        all_part_operators_seen = false;
                        break;
                    }
                }
                if (part_finished && all_part_operators_seen) {
                    closed_parts.insert(entry.second);
                }
            }
        }
        for (WorkGroup& group : study.groups) {
            const bool closed = closed_parts.count(group.part_index) != 0;
            if (!closed) {
                group.result.stability = Stability::Provisional;
                group.result.release_allowed = false;
                group.result.provisional_repeatability =
                    group.result.repeatability;
                group.result.provisional_reproducibility =
                    group.result.reproducibility;
                group.result.provisional_total_variation =
                    group.result.total_variation;
                group.result.repeatability.reset();
                group.result.reproducibility.reset();
                group.result.total_variation.reset();
                group.result.bias_from_part_center.reset();
                group.result.operator_effect.reset();
                group.result.interaction_effect.reset();
                any_provisional = true;
            }
        }
    }

    for (WorkGroup& group : study.groups) {
        if (group.result.status == GroupStatus::Normal &&
            group.result.stability == Stability::Final) {
            group.result.release_allowed = true;
        } else {
            group.result.release_allowed = false;
        }
        group.result.analyzable =
            (group.result.status == GroupStatus::Normal ||
             group.result.status == GroupStatus::RetestOutlier) &&
            group.result.stability == Stability::Final;
        if (!group.result.release_allowed &&
            group.result.stability == Stability::Final) {
            result.retest_group_ids.push_back(group.result.group_id);
        }
        result.groups.push_back(std::move(group.result));
    }

    const bool prefix_incomplete = options.prefix_mode && !options.finalize;
    result.overall_conclusion_available =
        result.normal_group_count > 0 && !any_provisional && !prefix_incomplete;
    if (any_provisional || prefix_incomplete) {
        result.business_codes.push_back("E_PROVISIONAL_PREFIX");
    }
    if (!result.overall_conclusion_available) {
        result.overall_conclusion_available = false;
        result.repeatability.reset();
        result.reproducibility.reset();
        result.between_group_variation.reset();
        result.part_variation.reset();
        result.interaction_variation.reset();
        result.grr.reset();
        result.total_variation.reset();
        result.observed_total_variation.reset();
    }
}

}  // namespace

const char* to_string(GroupStatus status) {
    switch (status) {
        case GroupStatus::Normal:
            return "NORMAL";
        case GroupStatus::IndeterminateSingleRepeat:
            return "INDETERMINATE_SINGLE_REPEAT";
        case GroupStatus::LowConfidenceConstant:
            return "LOW_CONFIDENCE_CONSTANT";
        case GroupStatus::RetestOutlier:
            return "RETEST_OUTLIER";
        case GroupStatus::Missing:
            return "MISSING";
    }
    return "UNKNOWN";
}

const char* to_string(Stability stability) {
    return stability == Stability::Final ? "FINAL" : "PROVISIONAL";
}

AnalysisResult analyze(const std::vector<Record>& records,
                       const AnalysisOptions& options) {
    AnalysisResult result;
    result.record_count = records.size();
    if (records.empty()) {
        return result;
    }

    std::vector<WorkStudy> studies;
    std::unordered_map<std::string, std::size_t> study_index;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const Record& record = records[i];
        auto [it, inserted] = study_index.emplace(record.study_id, studies.size());
        if (inserted) {
            studies.emplace_back();
            studies.back().result.study_id = record.study_id;
        }
        WorkStudy& study = studies[it->second];
        study.record_indices.push_back(i);
    }

    for (WorkStudy& study : studies) {
        study.result.record_count = study.record_indices.size();
        std::unordered_map<std::string, std::size_t> group_index;
        for (std::size_t record_index : study.record_indices) {
            const Record& record = records[record_index];
            auto [op_it, op_inserted] =
                study.operator_index.emplace(record.operator_id,
                                             study.operators.size());
            if (op_inserted) {
                study.operators.push_back(record.operator_id);
            }
            auto [part_it, part_inserted] =
                study.part_index.emplace(record.part_id, study.parts.size());
            if (part_inserted) {
                study.parts.push_back(record.part_id);
            }
            const std::string key = join_key(record.operator_id, record.part_id);
            auto [group_it, group_inserted] =
                group_index.emplace(key, study.groups.size());
            if (group_inserted) {
                study.groups.emplace_back();
                WorkGroup& group = study.groups.back();
                group.result.operator_id = record.operator_id;
                group.result.part_id = record.part_id;
                group.result.group_id = format_group_id(record.operator_id,
                                                        record.part_id);
                group.operator_index = op_it->second;
                group.part_index = part_it->second;
            }
            study.groups[group_it->second].record_indices.push_back(record_index);
        }

        // Build support scales before classifying a degenerate-MAD spike.  The
        // current group is excluded so a single huge reading cannot inflate its
        // own detection threshold.
        std::vector<std::vector<Numeric>> raw_values(study.groups.size());
        for (std::size_t g = 0; g < study.groups.size(); ++g) {
            for (std::size_t record_index : study.groups[g].record_indices) {
                raw_values[g].push_back(
                    static_cast<Numeric>(records[record_index].value));
            }
        }
        auto raw_variance = [](const std::vector<Numeric>& values) -> Numeric {
            if (values.size() < 2 || all_values_constant(values)) {
                return 0.0L;
            }
            return sample_variance(values);
        };
        std::vector<Numeric> group_support(study.groups.size(), 0.0L);
        for (std::size_t g = 0; g < study.groups.size(); ++g) {
            Numeric numerator = 0.0L;
            Numeric denominator = 0.0L;
            for (std::size_t other = 0; other < study.groups.size(); ++other) {
                if (other == g ||
                    study.groups[other].part_index != study.groups[g].part_index) {
                    continue;
                }
                const Numeric variance = raw_variance(raw_values[other]);
                if (variance > 0.0L) {
                    const Numeric degrees =
                        static_cast<Numeric>(raw_values[other].size() - 1);
                    numerator += degrees * variance;
                    denominator += degrees;
                }
            }
            if (denominator <= 0.0L) {
                for (std::size_t other = 0; other < study.groups.size(); ++other) {
                    if (other == g) continue;
                    const Numeric variance = raw_variance(raw_values[other]);
                    if (variance > 0.0L) {
                        const Numeric degrees =
                            static_cast<Numeric>(raw_values[other].size() - 1);
                        numerator += degrees * variance;
                        denominator += degrees;
                    }
                }
            }
            if (denominator > 0.0L) {
                group_support[g] = std::sqrt(numerator / denominator);
            }
        }
        for (std::size_t g = 0; g < study.groups.size(); ++g) {
            initialize_group(study.groups[g], records, study.result.study_id,
                             options.detect_outliers, group_support[g]);
        }

        if (options.infer_missing_cells && study.operators.size() > 1 &&
            study.parts.size() > 1) {
            std::unordered_set<std::string> existing;
            existing.reserve(study.groups.size());
            for (const WorkGroup& group : study.groups) {
                existing.insert(group.result.group_id);
            }
            for (std::size_t o = 0; o < study.operators.size(); ++o) {
                for (std::size_t p = 0; p < study.parts.size(); ++p) {
                    const std::string id =
                        format_group_id(study.operators[o], study.parts[p]);
                    if (existing.count(id) != 0) {
                        continue;
                    }
                    WorkGroup missing;
                    missing.result.operator_id = study.operators[o];
                    missing.result.part_id = study.parts[p];
                    missing.result.group_id = id;
                    missing.result.status = GroupStatus::Missing;
                    missing.operator_index = o;
                    missing.part_index = p;
                    add_reason(missing.result, to_reason(GroupStatus::Missing));
                    study.groups.push_back(std::move(missing));
                }
            }
        }

        for (WorkGroup& group : study.groups) {
            if (group.result.status == GroupStatus::Normal ||
                group.result.status == GroupStatus::RetestOutlier) {
                group.included_in_model = group.result.effective_repeat_count > 0;
            }
        }

        std::vector<Numeric> operator_effects;
        std::vector<Numeric> part_effects;
        std::vector<Numeric> residuals;
        std::vector<Numeric> cell_weights;
        std::vector<Numeric> cell_noise_variance;
        fit_additive_effects(study, operator_effects, part_effects, residuals,
                             cell_weights, cell_noise_variance);

        Numeric ev_numerator = 0.0L;
        Numeric ev_denominator = 0.0L;
        Numeric cell_noise_sum = 0.0L;
        Numeric weight_sum = 0.0L;
        for (std::size_t g = 0; g < study.groups.size(); ++g) {
            const WorkGroup& group = study.groups[g];
            if (!group.included_in_model) {
                continue;
            }
            if (group.result.effective_repeat_count >= 2 &&
                group.robust_within_variance > 0.0L) {
                const Numeric degrees =
                    static_cast<Numeric>(group.result.effective_repeat_count - 1);
                ev_numerator += degrees * group.robust_within_variance;
                ev_denominator += degrees;
            }
            cell_noise_sum += cell_weights[g] * cell_noise_variance[g];
            weight_sum += cell_weights[g];
        }
        const Numeric ev_variance =
            ev_denominator > 0.0L ? ev_numerator / ev_denominator : 0.0L;

        std::vector<Numeric> operator_weights(study.operators.size(), 0.0L);
        std::vector<Numeric> part_weights(study.parts.size(), 0.0L);
        for (std::size_t g = 0; g < study.groups.size(); ++g) {
            if (!study.groups[g].included_in_model) {
                continue;
            }
            operator_weights[study.groups[g].operator_index] += cell_weights[g];
            part_weights[study.groups[g].part_index] += cell_weights[g];
        }
        const Numeric raw_operator_variance =
            weighted_sample_variance(operator_effects, operator_weights);
        const Numeric raw_part_variance =
            weighted_sample_variance(part_effects, part_weights);

        const Numeric mean_cell_noise =
            weight_sum > 0.0L ? cell_noise_sum / weight_sum : 0.0L;
        Numeric harmonic_parts = 0.0L;
        Numeric parts_per_operator = 0.0L;
        for (Numeric weight : operator_weights) {
            if (weight > 0.0L) {
                parts_per_operator += 1.0L;
            }
        }
        if (parts_per_operator > 0.0L) {
            harmonic_parts = parts_per_operator;
        }
        Numeric harmonic_operators = 0.0L;
        for (Numeric weight : part_weights) {
            if (weight > 0.0L) {
                harmonic_operators += 1.0L;
            }
        }

        const Numeric operator_correction =
            harmonic_parts > 0.0L ? mean_cell_noise / harmonic_parts : 0.0L;
        const Numeric part_correction =
            harmonic_operators > 0.0L ? mean_cell_noise / harmonic_operators
                                      : 0.0L;
        const Numeric operator_variance =
            std::max<Numeric>(0.0L, raw_operator_variance - operator_correction);
        const Numeric part_variance =
            std::max<Numeric>(0.0L, raw_part_variance - part_correction);

        Numeric residual_square_sum = 0.0L;
        Numeric residual_weight_sum = 0.0L;
        for (std::size_t g = 0; g < study.groups.size(); ++g) {
            if (!study.groups[g].included_in_model) {
                continue;
            }
            residual_square_sum += cell_weights[g] * residuals[g] * residuals[g];
            residual_weight_sum += cell_weights[g];
        }
        const Numeric residual_variance =
            residual_weight_sum > 0.0L ? residual_square_sum / residual_weight_sum
                                       : 0.0L;
        const Numeric interaction_variance =
            std::max<Numeric>(0.0L, residual_variance - mean_cell_noise);
        const Numeric reproducibility_variance =
            operator_variance + interaction_variance;

        std::unordered_map<std::size_t, Numeric> part_center;
        std::unordered_map<std::size_t, Numeric> part_center_weight;
        for (const WorkGroup& group : study.groups) {
            if (!group.included_in_model) {
                continue;
            }
            const Numeric weight = static_cast<Numeric>(
                std::max<std::size_t>(1, group.result.effective_repeat_count));
            part_center[group.part_index] += weight * group.location;
            part_center_weight[group.part_index] += weight;
        }
        for (auto& entry : part_center) {
            if (part_center_weight[entry.first] > 0.0L) {
                entry.second /= part_center_weight[entry.first];
            }
        }

        std::unordered_map<std::size_t, std::vector<Numeric>> normal_part_means;
        for (const WorkGroup& group : study.groups) {
            if ((group.result.status == GroupStatus::Normal ||
                 group.result.status == GroupStatus::RetestOutlier) &&
                group.result.effective_repeat_count >= 2) {
                normal_part_means[group.part_index].push_back(group.location);
            }
        }
        std::unordered_map<std::size_t, Numeric> part_group_sd;
        Numeric between_group_square_sum = 0.0L;
        std::size_t between_group_count = 0;
        for (const auto& entry : normal_part_means) {
            if (entry.second.size() < 2) {
                part_group_sd[entry.first] = 0.0L;
                continue;
            }
            const Numeric variance = sample_variance(entry.second);
            part_group_sd[entry.first] = std::sqrt(std::max<Numeric>(0.0L, variance));
            between_group_square_sum += variance;
            ++between_group_count;
        }

        for (std::size_t g = 0; g < study.groups.size(); ++g) {
            WorkGroup& group = study.groups[g];
            if (!group.included_in_model) {
                continue;
            }
            const Numeric operator_effect = operator_effects[group.operator_index];
            const Numeric noise_variance = cell_noise_variance[g];
            const Numeric shrink =
                interaction_variance + noise_variance > 1e-18L
                    ? std::sqrt(interaction_variance /
                                (interaction_variance + noise_variance))
                    : 0.0L;
            const Numeric interaction_effect = residuals[g] * shrink;
            const Numeric between_effect =
                std::sqrt(operator_effect * operator_effect +
                          interaction_effect * interaction_effect);
            const Numeric bias = std::fabs(group.location -
                                           part_center[group.part_index]);
            group.result.operator_effect = optional_double(operator_effect);
            group.result.interaction_effect = optional_double(interaction_effect);
            group.result.bias_from_part_center = optional_double(bias);
            auto between_it = part_group_sd.find(group.part_index);
            Numeric primary_between = between_effect;
            if (between_it != part_group_sd.end()) {
                group.result.part_group_reproducibility =
                    optional_double(between_it->second);
                primary_between = between_it->second;
            }
            group.result.model_reproducibility = optional_double(between_effect);
            group.result.reproducibility = optional_double(primary_between);
            if (group.result.effective_repeat_count >= 2 &&
                group.robust_within_variance > 0.0L) {
                group.result.total_variation = optional_double(
                    std::sqrt(group.robust_within_variance +
                              primary_between * primary_between));
            }
        }

        study.result.repeatability = optional_double(std::sqrt(ev_variance));
        study.result.reproducibility =
            optional_double(std::sqrt(reproducibility_variance));
        if (between_group_count > 0) {
            study.result.between_group_variation = optional_double(std::sqrt(
                between_group_square_sum /
                static_cast<Numeric>(between_group_count)));
        }
        study.result.part_variation = optional_double(std::sqrt(part_variance));
        study.result.interaction_variation =
            optional_double(std::sqrt(interaction_variance));
        study.result.grr = optional_double(std::sqrt(
            ev_variance + reproducibility_variance));
        study.result.total_variation = optional_double(std::sqrt(
            ev_variance + reproducibility_variance + part_variance));

        std::vector<Numeric> all_good_values;
        for (const WorkGroup& group : study.groups) {
            if (!group.included_in_model) {
                continue;
            }
            for (std::size_t i = 0; i < group.values.size(); ++i) {
                if (!group.outlier_flags.empty() && group.outlier_flags[i]) {
                    continue;
                }
                all_good_values.push_back(group.values[i]);
            }
        }
        if (all_good_values.size() >= 2) {
            const Numeric observed_mean = mean_of(all_good_values);
            study.result.observed_total_variation = optional_double(
                std::sqrt(raw_within_variance(all_good_values, observed_mean)));
        }

        finalize_study(study, records, options);
        result.studies.push_back(study.result);
    }

    // Conservative cross-study release summary.  A key may recur in several
    // studies; release is permitted only when every occurrence is normal and
    // final, so an outlier or insufficient cell in any study blocks release.
    struct AggregateWork {
        ReleaseAggregate aggregate;
        std::set<std::string> studies;
        std::set<std::string> reasons;
        bool first = true;
    };
    std::unordered_map<std::string, std::size_t> aggregate_index;
    std::vector<AggregateWork> aggregate_work;
    for (const StudyResult& study : result.studies) {
        for (const GroupResult& group : study.groups) {
            const std::string key = join_key(group.operator_id, group.part_id);
            auto [it, inserted] =
                aggregate_index.emplace(key, aggregate_work.size());
            if (inserted) {
                aggregate_work.emplace_back();
                AggregateWork& work = aggregate_work.back();
                work.aggregate.operator_id = group.operator_id;
                work.aggregate.part_id = group.part_id;
                work.aggregate.group_id = group.group_id;
                work.aggregate.release_allowed = true;
            }
            AggregateWork& work = aggregate_work[it->second];
            ++work.aggregate.occurrences;
            work.studies.insert(study.study_id);
            work.aggregate.release_allowed =
                work.aggregate.release_allowed && group.release_allowed &&
                group.status == GroupStatus::Normal &&
                group.stability == Stability::Final;
            work.aggregate.total_outlier_repeats += group.outlier_repeat_count;
            switch (group.status) {
                case GroupStatus::IndeterminateSingleRepeat:
                    ++work.aggregate.indeterminate_occurrences;
                    break;
                case GroupStatus::LowConfidenceConstant:
                    ++work.aggregate.low_confidence_occurrences;
                    break;
                case GroupStatus::RetestOutlier:
                    ++work.aggregate.outlier_occurrences;
                    break;
                case GroupStatus::Missing:
                    ++work.aggregate.missing_occurrences;
                    break;
                case GroupStatus::Normal:
                    break;
            }
            for (const std::string& reason : group.reason_categories) {
                work.reasons.insert(reason);
            }
        }
    }

    std::vector<std::size_t> order(aggregate_work.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&aggregate_work](std::size_t a,
                                                            std::size_t b) {
        const ReleaseAggregate& left = aggregate_work[a].aggregate;
        const ReleaseAggregate& right = aggregate_work[b].aggregate;
        if (left.operator_id != right.operator_id) {
            return left.operator_id < right.operator_id;
        }
        return left.part_id < right.part_id;
    });
    for (std::size_t index : order) {
        AggregateWork& work = aggregate_work[index];
        work.aggregate.study_ids.assign(work.studies.begin(), work.studies.end());
        work.aggregate.reason_categories.assign(work.reasons.begin(),
                                                work.reasons.end());
        result.release_summary.push_back(std::move(work.aggregate));
    }
    return result;
}

namespace {

struct ReferenceColumns {
    int study = -1;
    int op = -1;
    int part = -1;
    int repeatability = -1;
    int reproducibility = -1;
    int total = -1;
};

bool parse_reference_header(const std::vector<std::string>& fields,
                            ReferenceColumns& columns) {
    const std::unordered_set<std::string> study_aliases = {
        "study", "studyid", "studyno", "run", "batch", "研究编号"};
    const std::unordered_set<std::string> op_aliases = {
        "operator", "operatorid", "op", "appraiser", "操作者", "操作者标识"};
    const std::unordered_set<std::string> part_aliases = {
        "part", "partid", "workpiece", "workpieceid", "工件", "工件编号"};
    const std::unordered_set<std::string> repeatability_aliases = {
        "repeatability", "within", "withinrepeatability", "ev", "重复性",
        "组内重复性"};
    const std::unordered_set<std::string> reproducibility_aliases = {
        "reproducibility", "between", "betweenreproducibility", "av", "再现性",
        "组间再现性"};
    const std::unordered_set<std::string> total_aliases = {
        "totalvariation", "total", "tv", "overallvariation", "总变差"};
    columns.study = find_column(fields, study_aliases);
    columns.op = find_column(fields, op_aliases);
    columns.part = find_column(fields, part_aliases);
    columns.repeatability = find_column(fields, repeatability_aliases);
    columns.reproducibility = find_column(fields, reproducibility_aliases);
    columns.total = find_column(fields, total_aliases);
    return columns.study >= 0 &&
           (columns.repeatability >= 0 || columns.reproducibility >= 0 ||
            columns.total >= 0);
}

bool optional_number_field(const std::vector<std::string>& fields,
                           int index,
                           std::optional<double>& value,
                           bool& invalid) {
    invalid = false;
    if (index < 0 || static_cast<std::size_t>(index) >= fields.size()) {
        value.reset();
        return true;
    }
    const std::string text = trim(fields[static_cast<std::size_t>(index)]);
    if (text.empty() || text == "-" || text == "NA" || text == "null") {
        value.reset();
        return true;
    }
    double parsed = 0.0;
    if (!parse_number(text, parsed)) {
        value.reset();
        invalid = true;
        return false;
    }
    value = parsed;
    return true;
}

std::string reference_key(const std::string& study,
                          const std::string& op,
                          const std::string& part) {
    return study + '\x1e' + op + '\x1f' + part;
}

double relative_error(double observed, double reference) {
    const double difference = std::fabs(observed - reference);
    const double denominator = std::max(std::fabs(reference), 1e-12);
    if (difference <= 1e-12 && denominator <= 1e-12) {
        return 0.0;
    }
    return difference / denominator;
}

RelativeError summarize_errors(std::vector<double> errors) {
    RelativeError summary;
    summary.compared = errors.size();
    if (errors.empty()) {
        return summary;
    }
    std::sort(errors.begin(), errors.end());
    const std::size_t middle = errors.size() / 2;
    summary.median_relative_error =
        (errors.size() & 1U) != 0
            ? errors[middle]
            : (errors[middle - 1] + errors[middle]) / 2.0;
    const std::size_t p90_index = static_cast<std::size_t>(
        std::ceil(0.90 * static_cast<double>(errors.size() - 1)));
    summary.p90_relative_error = errors[std::min(p90_index, errors.size() - 1)];
    summary.max_relative_error = errors.back();
    summary.pass_8_percent = summary.median_relative_error <= 0.08;
    summary.pass_10_percent = summary.median_relative_error <= 0.10;
    summary.pass_12_percent = summary.median_relative_error <= 0.12;
    return summary;
}

void write_json_string(std::ostream& out, const std::string& value) {
    out.put('"');
    for (const unsigned char ch : value) {
        switch (ch) {
            case '"':
                out << "\\\"";
                break;
            case '\\':
                out << "\\\\";
                break;
            case '\b':
                out << "\\b";
                break;
            case '\f':
                out << "\\f";
                break;
            case '\n':
                out << "\\n";
                break;
            case '\r':
                out << "\\r";
                break;
            case '\t':
                out << "\\t";
                break;
            default:
                if (ch < 0x20) {
                    out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << static_cast<int>(ch) << std::dec << std::setfill(' ');
                } else {
                    out.put(static_cast<char>(ch));
                }
                break;
        }
    }
    out.put('"');
}

void write_optional_number(std::ostream& out,
                           const std::optional<double>& value) {
    if (!value.has_value()) {
        out << "null";
    } else {
        out << sanitize_float(*value);
    }
}

std::string indentation(int level, bool pretty) {
    return pretty ? std::string(static_cast<std::size_t>(level) * 2, ' ')
                  : std::string();
}

void write_error_summary(std::ostream& out,
                         const RelativeError& summary,
                         double limit,
                         bool pretty,
                         int level) {
    const std::string pad = indentation(level, pretty);
    const std::string pad2 = indentation(level + 1, pretty);
    out << "{" << (pretty ? "\n" : "");
    out << pad2 << "\"compared\": " << summary.compared << ",";
    if (pretty) out << "\n";
    out << pad2 << "\"median_relative_error\": "
        << sanitize_float(summary.median_relative_error) << ",";
    if (pretty) out << "\n";
    out << pad2 << "\"p90_relative_error\": "
        << sanitize_float(summary.p90_relative_error) << ",";
    if (pretty) out << "\n";
    out << pad2 << "\"max_relative_error\": "
        << sanitize_float(summary.max_relative_error) << ",";
    if (pretty) out << "\n";
    out << pad2 << "\"limit\": " << sanitize_float(limit) << ",";
    if (pretty) out << "\n";
    out << pad2 << "\"pass_8_percent\": "
        << (summary.compared > 0 && summary.pass_8_percent ? "true" : "false")
        << ","; if (pretty) out << "\n";
    out << pad2 << "\"pass_10_percent\": "
        << (summary.compared > 0 && summary.pass_10_percent ? "true" : "false")
        << ","; if (pretty) out << "\n";
    out << pad2 << "\"pass_12_percent\": "
        << (summary.compared > 0 && summary.pass_12_percent ? "true" : "false")
        << ","; if (pretty) out << "\n";
    out << pad2 << "\"pass\": "
        << (summary.compared > 0 && summary.median_relative_error <= limit
                ? "true"
                : "false");
    if (pretty) out << "\n";
    out << pad << "}";
}

void write_group(std::ostream& out,
                 const GroupResult& group,
                 bool pretty,
                 int level) {
    const std::string pad = indentation(level, pretty);
    const std::string pad2 = indentation(level + 1, pretty);
    const bool newline = pretty;
    out << "{" << (newline ? "\n" : "");
    out << pad2 << "\"group_id\": ";
    write_json_string(out, group.group_id);
    out << ","; if (newline) out << "\n";
    out << pad2 << "\"operator_id\": ";
    write_json_string(out, group.operator_id);
    out << ","; if (newline) out << "\n";
    out << pad2 << "\"part_id\": ";
    write_json_string(out, group.part_id);
    out << ","; if (newline) out << "\n";
    out << pad2 << "\"status\": ";
    write_json_string(out, to_string(group.status));
    out << ","; if (newline) out << "\n";
    out << pad2 << "\"stability\": ";
    write_json_string(out, to_string(group.stability));
    out << ","; if (newline) out << "\n";
    out << pad2 << "\"observed\": " << (group.observed ? "true" : "false")
        << ","; if (newline) out << "\n";
    out << pad2 << "\"analyzable\": " << (group.analyzable ? "true" : "false")
        << ","; if (newline) out << "\n";
    out << pad2 << "\"release_allowed\": "
        << (group.release_allowed ? "true" : "false") << ",";
    if (newline) out << "\n";
    std::string decision = "RETEST";
    if (group.stability == Stability::Provisional) {
        decision = "PROVISIONAL";
    } else if (group.release_allowed) {
        decision = "RELEASE";
    } else if (group.status == GroupStatus::IndeterminateSingleRepeat) {
        decision = "INDETERMINATE";
    } else if (group.status == GroupStatus::LowConfidenceConstant) {
        decision = "LOW_CONFIDENCE";
    } else if (group.status == GroupStatus::Missing) {
        decision = "MISSING";
    }
    out << pad2 << "\"release_decision\": ";
    write_json_string(out, decision);
    out << ","; if (newline) out << "\n";
    out << pad2 << "\"requires_retest\": "
        << ((!group.release_allowed && group.stability == Stability::Final)
                ? "true"
                : "false")
        << ",";
    if (newline) out << "\n";
    out << pad2 << "\"repeat_count\": " << group.repeat_count << ",";
    if (newline) out << "\n";
    out << pad2 << "\"effective_repeat_count\": "
        << group.effective_repeat_count << ","; if (newline) out << "\n";
    out << pad2 << "\"outlier_repeat_count\": "
        << group.outlier_repeat_count << ","; if (newline) out << "\n";
    out << pad2 << "\"outlier_repeat_ids\": [";
    for (std::size_t i = 0; i < group.outlier_repeat_ids.size(); ++i) {
        if (i != 0) out << ", ";
        write_json_string(out, group.outlier_repeat_ids[i]);
    }
    out << "],"; if (newline) out << "\n";
    out << pad2 << "\"outlier_values\": [";
    for (std::size_t i = 0; i < group.outlier_values.size(); ++i) {
        if (i != 0) out << ", ";
        out << sanitize_float(group.outlier_values[i]);
    }
    out << "],"; if (newline) out << "\n";
    out << pad2 << "\"reason_categories\": [";
    for (std::size_t i = 0; i < group.reason_categories.size(); ++i) {
        if (i != 0) out << ", ";
        write_json_string(out, group.reason_categories[i]);
    }
    out << "],"; if (newline) out << "\n";

    auto write_named_optional = [&](const char* name,
                                    const std::optional<double>& value,
                                    bool comma = true) {
        out << pad2 << '"' << name << "\": ";
        write_optional_number(out, value);
        if (comma) out << ",";
        if (newline) out << "\n";
    };
    write_named_optional("mean", group.mean);
    write_named_optional("repeatability", group.repeatability);
    write_named_optional("within_repeatability", group.repeatability);
    write_named_optional("reproducibility", group.reproducibility);
    write_named_optional("between_reproducibility", group.reproducibility);
    write_named_optional("model_reproducibility", group.model_reproducibility);
    write_named_optional("part_group_reproducibility",
                         group.part_group_reproducibility);
    write_named_optional("total_variation", group.total_variation);
    write_named_optional("bias_from_part_center", group.bias_from_part_center);
    write_named_optional("operator_effect", group.operator_effect);
    write_named_optional("interaction_effect", group.interaction_effect);

    out << pad2 << "\"provisional\": {";
    if (newline) out << "\n";
    const std::string pad3 = indentation(level + 2, pretty);
    out << pad3 << "\"repeatability\": ";
    write_optional_number(out, group.provisional_repeatability);
    out << ","; if (newline) out << "\n";
    out << pad3 << "\"reproducibility\": ";
    write_optional_number(out, group.provisional_reproducibility);
    out << ","; if (newline) out << "\n";
    out << pad3 << "\"total_variation\": ";
    write_optional_number(out, group.provisional_total_variation);
    if (newline) out << "\n";
    out << pad2 << "}";
    if (newline) out << "\n";
    out << pad << "}";
}

void write_variation(std::ostream& out,
                     const StudyResult& study,
                     bool pretty,
                     int level) {
    const std::string pad = indentation(level, pretty);
    const std::string pad2 = indentation(level + 1, pretty);
    out << "{" << (pretty ? "\n" : "");
    auto field = [&](const char* name, const std::optional<double>& value,
                     bool comma) {
        out << pad2 << '"' << name << "\": ";
        write_optional_number(out, value);
        if (comma) out << ",";
        if (pretty) out << "\n";
    };
    field("repeatability", study.repeatability, true);
    field("reproducibility", study.reproducibility, true);
    field("between_group_variation", study.between_group_variation, true);
    field("part_variation", study.part_variation, true);
    field("interaction_variation", study.interaction_variation, true);
    field("grr", study.grr, true);
    field("total_variation", study.total_variation, true);
    field("observed_total_variation", study.observed_total_variation, false);
    out << pad << "}";
}

std::string study_status(const StudyResult& study) {
    if (study.all_groups_indeterminate) {
        return "E_INDETERMINATE";
    }
    if (std::find(study.business_codes.begin(), study.business_codes.end(),
                  "E_PROVISIONAL_PREFIX") != study.business_codes.end()) {
        return "E_PROVISIONAL_PREFIX";
    }
    for (const GroupResult& group : study.groups) {
        if (group.stability == Stability::Final && !group.release_allowed) {
            return "E_RETEST_REQUIRED";
        }
    }
    if (study.overall_conclusion_available) {
        return "OK";
    }
    if (study.retest_group_count > 0 || study.missing_group_count > 0) {
        return "E_RETEST_REQUIRED";
    }
    return "E_NO_CONCLUSION";
}

void write_study(std::ostream& out,
                 const StudyResult& study,
                 bool pretty,
                 int level) {
    const std::string pad = indentation(level, pretty);
    const std::string pad2 = indentation(level + 1, pretty);
    const bool newline = pretty;
    out << "{" << (newline ? "\n" : "");
    out << pad2 << "\"study_id\": ";
    write_json_string(out, study.study_id);
    out << ","; if (newline) out << "\n";
    out << pad2 << "\"status\": ";
    write_json_string(out, study_status(study));
    out << ","; if (newline) out << "\n";
    out << pad2 << "\"business_codes\": [";
    for (std::size_t i = 0; i < study.business_codes.size(); ++i) {
        if (i != 0) out << ", ";
        write_json_string(out, study.business_codes[i]);
    }
    out << "],"; if (newline) out << "\n";
    out << pad2 << "\"record_count\": " << study.record_count << ",";
    if (newline) out << "\n";
    out << pad2 << "\"all_groups_indeterminate\": "
        << (study.all_groups_indeterminate ? "true" : "false") << ",";
    if (newline) out << "\n";
    out << pad2 << "\"overall_conclusion_available\": "
        << (study.overall_conclusion_available ? "true" : "false") << ",";
    if (newline) out << "\n";
    out << pad2 << "\"group_counts\": {";
    if (newline) out << "\n";
    const std::string pad3 = indentation(level + 2, pretty);
    out << pad3 << "\"observed\": " << study.observed_group_count << ",";
    if (newline) out << "\n";
    out << pad3 << "\"expected\": " << study.expected_group_count << ",";
    if (newline) out << "\n";
    out << pad3 << "\"normal\": " << study.normal_group_count << ",";
    if (newline) out << "\n";
    out << pad3 << "\"indeterminate\": " << study.indeterminate_group_count
        << ","; if (newline) out << "\n";
    out << pad3 << "\"low_confidence\": " << study.low_confidence_group_count
        << ","; if (newline) out << "\n";
    out << pad3 << "\"retest_outlier\": " << study.retest_group_count << ",";
    if (newline) out << "\n";
    out << pad3 << "\"missing\": " << study.missing_group_count;
    if (newline) out << "\n";
    out << pad2 << "},"; if (newline) out << "\n";
    out << pad2 << "\"variation\": ";
    write_variation(out, study, pretty, level + 1);
    out << ","; if (newline) out << "\n";
    out << pad2 << "\"groups\": [";
    if (newline) out << "\n";
    for (std::size_t i = 0; i < study.groups.size(); ++i) {
        out << indentation(level + 2, pretty);
        write_group(out, study.groups[i], pretty, level + 2);
        if (i + 1 != study.groups.size()) out << ",";
        if (newline) out << "\n";
    }
    out << pad2 << "],"; if (newline) out << "\n";

    out << pad2 << "\"retest_list\": [";
    std::vector<const GroupResult*> retest;
    for (const GroupResult& group : study.groups) {
        if (!group.release_allowed && group.stability == Stability::Final) {
            retest.push_back(&group);
        }
    }
    if (!retest.empty() && newline) out << "\n";
    for (std::size_t i = 0; i < retest.size(); ++i) {
        const GroupResult& group = *retest[i];
        out << indentation(level + 2, pretty) << "{";
        if (newline) out << "\n";
        const std::string pad3 = indentation(level + 3, pretty);
        out << pad3 << "\"group_id\": ";
        write_json_string(out, group.group_id);
        out << ","; if (newline) out << "\n";
        out << pad3 << "\"operator_id\": ";
        write_json_string(out, group.operator_id);
        out << ","; if (newline) out << "\n";
        out << pad3 << "\"part_id\": ";
        write_json_string(out, group.part_id);
        out << ","; if (newline) out << "\n";
        out << pad3 << "\"status\": ";
        write_json_string(out, to_string(group.status));
        out << ","; if (newline) out << "\n";
        out << pad3 << "\"outlier_repeat_count\": "
            << group.outlier_repeat_count << ","; if (newline) out << "\n";
        out << pad3 << "\"outlier_repeat_ids\": [";
        for (std::size_t r = 0; r < group.outlier_repeat_ids.size(); ++r) {
            if (r != 0) out << ", ";
            write_json_string(out, group.outlier_repeat_ids[r]);
        }
        out << "],"; if (newline) out << "\n";
        out << pad3 << "\"reason_categories\": [";
        for (std::size_t r = 0; r < group.reason_categories.size(); ++r) {
            if (r != 0) out << ", ";
            write_json_string(out, group.reason_categories[r]);
        }
        out << "]";
        if (newline) out << "\n";
        out << indentation(level + 2, pretty) << "}";
        if (i + 1 != retest.size()) out << ",";
        if (newline) out << "\n";
    }
    out << pad2 << "],"; if (newline) out << "\n";
    auto write_ids = [&](const char* name,
                         const std::vector<std::string>& ids,
                         bool comma) {
        out << pad2 << '"' << name << "\": [";
        for (std::size_t i = 0; i < ids.size(); ++i) {
            if (i != 0) out << ", ";
            write_json_string(out, ids[i]);
        }
        out << "]";
        if (comma) out << ",";
        if (newline) out << "\n";
    };
    write_ids("indeterminate_group_ids", study.indeterminate_group_ids, true);
    write_ids("low_confidence_group_ids", study.low_confidence_group_ids, false);
    if (newline) out << "\n";
    out << pad << "}";
}

std::string csv_escape(const std::string& input) {
    if (input.find_first_of(",\"\n\r") == std::string::npos) {
        return input;
    }
    std::string result = "\"";
    for (char ch : input) {
        if (ch == '"') {
            result += "\"\"";
        } else {
            result.push_back(ch);
        }
    }
    result.push_back('"');
    return result;
}

}  // namespace

bool parse_reference_text(const std::string& text,
                          ReferenceParseResult& out,
                          std::string& error) {
    out = ReferenceParseResult{};
    error.clear();
    std::istringstream stream(text);
    std::string line;
    std::size_t line_number = 0;
    char delimiter = '\0';
    bool delimiter_known = false;
    bool header_known = false;
    bool header_found = false;
    ReferenceColumns columns;

    while (std::getline(stream, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string stripped = trim(line);
        if (stripped.empty() || is_comment(stripped)) continue;
        if (!delimiter_known) {
            delimiter = detect_delimiter(stripped);
            delimiter_known = true;
        }
        std::vector<std::string> fields = split_fields(stripped, delimiter);
        if (!header_known) {
            header_known = true;
            if (parse_reference_header(fields, columns)) {
                header_found = true;
                continue;
            }
            if (fields.size() >= 6) {
                columns = {0, 1, 2, 3, 4, 5};
            } else if (fields.size() == 5) {
                columns = {0, 1, 2, 3, 4, -1};
            } else if (fields.size() == 2) {
                columns = {0, -1, -1, -1, -1, 1};
            }
        }
        if (!header_found && columns.study < 0) {
            out.warnings.push_back("line " + std::to_string(line_number) +
                                   ": no usable reference columns");
            continue;
        }
        if (static_cast<std::size_t>(columns.study) >= fields.size()) {
            out.warnings.push_back("line " + std::to_string(line_number) +
                                   ": skipped malformed reference row");
            continue;
        }
        ReferenceEntry entry;
        entry.line = line_number;
        entry.study_id = trim(fields[static_cast<std::size_t>(columns.study)]);
        if (columns.op >= 0 &&
            static_cast<std::size_t>(columns.op) < fields.size()) {
            entry.operator_id = trim(fields[static_cast<std::size_t>(columns.op)]);
        }
        if (columns.part >= 0 &&
            static_cast<std::size_t>(columns.part) < fields.size()) {
            entry.part_id = trim(fields[static_cast<std::size_t>(columns.part)]);
        }
        bool invalid = false;
        optional_number_field(fields, columns.repeatability,
                              entry.repeatability, invalid);
        bool invalid_reproducibility = false;
        optional_number_field(fields, columns.reproducibility,
                              entry.reproducibility, invalid_reproducibility);
        bool invalid_total = false;
        optional_number_field(fields, columns.total, entry.total_variation,
                              invalid_total);
        if (entry.study_id.empty() || (invalid || invalid_reproducibility ||
                                       invalid_total)) {
            out.warnings.push_back("line " + std::to_string(line_number) +
                                   ": skipped malformed reference row");
            continue;
        }
        out.entries.push_back(std::move(entry));
    }
    if (out.entries.empty()) {
        error = "no valid reference entries found";
        return false;
    }
    return true;
}

bool parse_reference_file(const std::string& path,
                          ReferenceParseResult& out,
                          std::string& error) {
    if (path == "-") {
        std::ostringstream buffer;
        buffer << std::cin.rdbuf();
        return parse_reference_text(buffer.str(), out, error);
    }
    std::ifstream input(path);
    if (!input) {
        error = "cannot open reference file: " + path;
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return parse_reference_text(buffer.str(), out, error);
}

ReferenceComparison compare_with_reference(
    const AnalysisResult& result,
    const std::vector<ReferenceEntry>& reference) {
    ReferenceComparison comparison;
    comparison.archive_loaded = true;
    std::vector<double> repeatability_errors;
    std::vector<double> reproducibility_errors;
    std::vector<double> total_errors;
    std::vector<double> group_total_errors;

    std::unordered_map<std::string, const GroupResult*> groups;
    std::unordered_map<std::string, const StudyResult*> studies;
    std::unordered_map<std::string, std::vector<double>> total_values_by_study;
    for (const StudyResult& study : result.studies) {
        studies[study.study_id] = &study;
        for (const GroupResult& group : study.groups) {
            groups[reference_key(study.study_id, group.operator_id,
                                 group.part_id)] = &group;
        }
    }

    std::unordered_set<std::string> group_level_totals;
    for (const ReferenceEntry& entry : reference) {
        if (!entry.total_variation.has_value()) continue;
        auto& values = total_values_by_study[entry.study_id];
        if (values.empty()) {
            values.push_back(*entry.total_variation);
        } else {
            double minimum = values.front();
            double maximum = values.front();
            for (double value : values) {
                minimum = std::min(minimum, value);
                maximum = std::max(maximum, value);
            }
            const double tolerance =
                std::max(1e-12, 1e-9 * std::max(std::fabs(maximum),
                                                std::fabs(minimum)));
            if (std::fabs(*entry.total_variation - minimum) > tolerance &&
                std::fabs(*entry.total_variation - maximum) > tolerance) {
                group_level_totals.insert(entry.study_id);
            }
            values.push_back(*entry.total_variation);
        }
    }

    std::unordered_set<std::string> total_studies_seen;
    for (const ReferenceEntry& reference_entry : reference) {
        const bool has_group = !reference_entry.operator_id.empty() &&
                               !reference_entry.part_id.empty() &&
                               reference_entry.operator_id != "*" &&
                               reference_entry.part_id != "*";
        if (has_group) {
            const std::string key = reference_key(
                reference_entry.study_id, reference_entry.operator_id,
                reference_entry.part_id);
            auto it = groups.find(key);
            if (it == groups.end()) {
                comparison.unmatched_archive_entries.push_back(reference_entry);
            } else {
                const GroupResult& group = *it->second;
                if (group.status == GroupStatus::Normal) {
                    if (reference_entry.repeatability.has_value() &&
                        group.repeatability.has_value()) {
                        repeatability_errors.push_back(relative_error(
                            *group.repeatability, *reference_entry.repeatability));
                    }
                    if (reference_entry.reproducibility.has_value() &&
                        group.reproducibility.has_value()) {
                        reproducibility_errors.push_back(relative_error(
                            *group.reproducibility,
                            *reference_entry.reproducibility));
                    }
                    if (reference_entry.total_variation.has_value() &&
                        group.total_variation.has_value() &&
                        group_level_totals.count(reference_entry.study_id) != 0) {
                        group_total_errors.push_back(relative_error(
                            *group.total_variation,
                            *reference_entry.total_variation));
                    }
                }
            }
        }

        if (reference_entry.total_variation.has_value() &&
            group_level_totals.count(reference_entry.study_id) == 0) {
            auto study_it = studies.find(reference_entry.study_id);
            if (study_it == studies.end()) {
                comparison.unmatched_archive_entries.push_back(reference_entry);
                continue;
            }
            if (total_studies_seen.insert(reference_entry.study_id).second &&
                study_it->second->total_variation.has_value()) {
                total_errors.push_back(relative_error(
                    *study_it->second->total_variation,
                    *reference_entry.total_variation));
            }
        }
    }

    comparison.group_repeatability = summarize_errors(repeatability_errors);
    comparison.group_reproducibility =
        summarize_errors(reproducibility_errors);
    comparison.study_total_variation = summarize_errors(total_errors);
    comparison.group_total_variation = summarize_errors(group_total_errors);
    if (comparison.group_repeatability.compared == 0 &&
        comparison.group_reproducibility.compared == 0 &&
        comparison.group_total_variation.compared == 0 &&
        comparison.study_total_variation.compared == 0) {
        comparison.warnings.push_back(
            "archive loaded, but no comparable study/group values were matched");
    }
    return comparison;
}

void write_json(const AnalysisResult& result,
                std::ostream& out,
                const ReferenceComparison* comparison,
                const JsonOptions& options) {
    const bool pretty = options.pretty;
    const std::string pad = indentation(1, pretty);
    const std::string pad2 = indentation(2, pretty);
    out << "{" << (pretty ? "\n" : "");
    out << pad << "\"schema_version\": 1,"; if (pretty) out << "\n";
    out << pad << "\"engine\": \"gage_rr_cpp17\","; if (pretty) out << "\n";
    out << pad << "\"record_count\": " << result.record_count << ",";
    if (pretty) out << "\n";
    out << pad << "\"study_count\": " << result.studies.size() << ",";
    if (pretty) out << "\n";
    out << pad << "\"studies\": [";
    if (!result.studies.empty() && pretty) out << "\n";
    for (std::size_t i = 0; i < result.studies.size(); ++i) {
        out << pad2;
        write_study(out, result.studies[i], pretty, 2);
        if (i + 1 != result.studies.size()) out << ",";
        if (pretty) out << "\n";
    }
    out << pad << "],"; if (pretty) out << "\n";
    out << pad << "\"release_summary\": [";
    if (!result.release_summary.empty() && pretty) out << "\n";
    for (std::size_t i = 0; i < result.release_summary.size(); ++i) {
        const ReleaseAggregate& aggregate = result.release_summary[i];
        out << pad2 << "{"; if (pretty) out << "\n";
        const std::string pad3 = indentation(3, pretty);
        out << pad3 << "\"group_id\": ";
        write_json_string(out, aggregate.group_id);
        out << ","; if (pretty) out << "\n";
        out << pad3 << "\"operator_id\": ";
        write_json_string(out, aggregate.operator_id);
        out << ","; if (pretty) out << "\n";
        out << pad3 << "\"part_id\": ";
        write_json_string(out, aggregate.part_id);
        out << ","; if (pretty) out << "\n";
        out << pad3 << "\"release_allowed\": "
            << (aggregate.release_allowed ? "true" : "false") << ",";
        if (pretty) out << "\n";
        out << pad3 << "\"occurrences\": " << aggregate.occurrences << ",";
        if (pretty) out << "\n";
        out << pad3 << "\"indeterminate_occurrences\": "
            << aggregate.indeterminate_occurrences << ",";
        if (pretty) out << "\n";
        out << pad3 << "\"low_confidence_occurrences\": "
            << aggregate.low_confidence_occurrences << ",";
        if (pretty) out << "\n";
        out << pad3 << "\"outlier_occurrences\": "
            << aggregate.outlier_occurrences << ",";
        if (pretty) out << "\n";
        out << pad3 << "\"missing_occurrences\": "
            << aggregate.missing_occurrences << ",";
        if (pretty) out << "\n";
        out << pad3 << "\"total_outlier_repeats\": "
            << aggregate.total_outlier_repeats << ",";
        if (pretty) out << "\n";
        out << pad3 << "\"study_ids\": [";
        for (std::size_t s = 0; s < aggregate.study_ids.size(); ++s) {
            if (s != 0) out << ", ";
            write_json_string(out, aggregate.study_ids[s]);
        }
        out << "],"; if (pretty) out << "\n";
        out << pad3 << "\"reason_categories\": [";
        for (std::size_t r = 0; r < aggregate.reason_categories.size(); ++r) {
            if (r != 0) out << ", ";
            write_json_string(out, aggregate.reason_categories[r]);
        }
        out << "]"; if (pretty) out << "\n";
        out << pad2 << "}";
        if (i + 1 != result.release_summary.size()) out << ",";
        if (pretty) out << "\n";
    }
    out << pad << "],"; if (pretty) out << "\n";
    out << pad << "\"warnings\": [";
    for (std::size_t i = 0; i < result.warnings.size(); ++i) {
        if (i != 0) out << ", ";
        write_json_string(out, result.warnings[i]);
    }
    out << "]";

    if (comparison != nullptr) {
        out << ","; if (pretty) out << "\n";
        out << pad << "\"reference_comparison\": {"; if (pretty) out << "\n";
        const std::string pad2ref = indentation(2, pretty);
        out << pad2ref << "\"archive_loaded\": "
            << (comparison->archive_loaded ? "true" : "false") << ",";
        if (pretty) out << "\n";
        out << pad2ref << "\"group_repeatability\": ";
        write_error_summary(out, comparison->group_repeatability, 0.08, pretty, 2);
        out << ","; if (pretty) out << "\n";
        out << pad2ref << "\"group_reproducibility\": ";
        write_error_summary(out, comparison->group_reproducibility, 0.08,
                            pretty, 2);
        out << ","; if (pretty) out << "\n";
        out << pad2ref << "\"group_total_variation\": ";
        write_error_summary(out, comparison->group_total_variation, 0.08,
                            pretty, 2);
        out << ","; if (pretty) out << "\n";
        out << pad2ref << "\"study_total_variation\": ";
        write_error_summary(out, comparison->study_total_variation, 0.10,
                            pretty, 2);
        out << ","; if (pretty) out << "\n";
        out << pad2ref << "\"warnings\": [";
        for (std::size_t i = 0; i < comparison->warnings.size(); ++i) {
            if (i != 0) out << ", ";
            write_json_string(out, comparison->warnings[i]);
        }
        out << "],"; if (pretty) out << "\n";
        out << pad2ref << "\"unmatched_archive_entry_count\": "
            << comparison->unmatched_archive_entries.size();
        if (pretty) out << "\n";
        out << pad << "}";
    }
    if (pretty) out << "\n";
    out << "}" << (pretty ? "\n" : "");
}

void write_csv(const AnalysisResult& result, std::ostream& out) {
    out << "study_id,study_status,record_count,study_repeatability,"
           "study_reproducibility,study_part_variation,study_total_variation,"
           "operator_id,part_id,group_id,group_status,stability,repeat_count,"
           "effective_repeat_count,outlier_repeat_count,release_allowed,"
           "repeatability,reproducibility,total_variation,reason_categories\n";
    auto csv_optional = [](const std::optional<double>& value) {
        return value.has_value() ? sanitize_float(*value) : std::string();
    };
    for (const StudyResult& study : result.studies) {
        for (const GroupResult& group : study.groups) {
            out << csv_escape(study.study_id) << ','
                << csv_escape(study_status(study)) << ',' << study.record_count
                << ',' << csv_optional(study.repeatability) << ','
                << csv_optional(study.reproducibility) << ','
                << csv_optional(study.part_variation) << ','
                << csv_optional(study.total_variation) << ','
                << csv_escape(group.operator_id) << ','
                << csv_escape(group.part_id) << ','
                << csv_escape(group.group_id) << ','
                << csv_escape(to_string(group.status)) << ','
                << csv_escape(to_string(group.stability)) << ','
                << group.repeat_count << ',' << group.effective_repeat_count
                << ',' << group.outlier_repeat_count << ','
                << (group.release_allowed ? "true" : "false") << ','
                << csv_optional(group.repeatability) << ','
                << csv_optional(group.reproducibility) << ','
                << csv_optional(group.total_variation);
            out << ',';
            for (std::size_t i = 0; i < group.reason_categories.size(); ++i) {
                if (i != 0) out << '|';
                out << group.reason_categories[i];
            }
            out << '\n';
        }
    }
}

}  // namespace gage_rr
