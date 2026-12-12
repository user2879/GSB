#include "strain_screen/tsv_io.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace strain_screen {
namespace {

std::string trim(std::string text) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    text.erase(text.begin(), std::find_if(text.begin(), text.end(), not_space));
    text.erase(std::find_if(text.rbegin(), text.rend(), not_space).base(), text.end());
    return text;
}

std::string lower_ascii(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

std::vector<std::string> split_delimited(const std::string& line, char delimiter) {
    std::vector<std::string> fields;
    std::string current;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
                current.push_back('"');
                ++i;
            } else {
                quoted = !quoted;
            }
            continue;
        }
        if (!quoted && ch == delimiter) {
            fields.push_back(trim(std::move(current)));
            current.clear();
            continue;
        }
        current.push_back(ch);
    }
    fields.push_back(trim(std::move(current)));
    return fields;
}

struct TextTable {
    explicit TextTable(const std::string& path) : path(path), input(path) {
        if (!input) {
            throw std::runtime_error("cannot open input file: " + path);
        }
    }

    bool next(std::vector<std::string>* fields) {
        std::string line;
        while (std::getline(input, line)) {
            ++line_number;
            if (line_number == 1 && line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            const std::string stripped = trim(line);
            if (stripped.empty() || stripped[0] == '#') {
                continue;
            }
            if (delimiter == '\0') {
                if (line.find('\t') != std::string::npos) {
                    delimiter = '\t';
                } else if (line.find(',') != std::string::npos) {
                    delimiter = ',';
                } else if (line.find(';') != std::string::npos) {
                    delimiter = ';';
                } else {
                    throw std::runtime_error("cannot infer delimiter in " + path +
                                             " at line " + std::to_string(line_number));
                }
            }
            *fields = split_delimited(line, delimiter);
            return true;
        }
        return false;
    }

    [[noreturn]] void fail(const std::string& message, int line) const {
        throw std::runtime_error(path + ":" + std::to_string(line) + ": " + message);
    }

    std::string path;
    std::ifstream input;
    char delimiter = '\0';
    int line_number = 0;
};

std::size_t find_column(const std::vector<std::string>& header,
                        const std::vector<std::string>& aliases,
                        const std::string& table_name,
                        bool required) {
    for (std::size_t i = 0; i < header.size(); ++i) {
        const std::string name = lower_ascii(trim(header[i]));
        for (const std::string& alias : aliases) {
            if (name == alias) {
                return i;
            }
        }
    }
    if (required) {
        std::string message = "missing required column in " + table_name + ": ";
        for (std::size_t i = 0; i < aliases.size(); ++i) {
            if (i != 0) {
                message += "/";
            }
            message += aliases[i];
        }
        throw std::runtime_error(message);
    }
    return std::numeric_limits<std::size_t>::max();
}

const std::string& field_at(const std::vector<std::string>& row,
                            std::size_t index,
                            const std::string& table_name,
                            int line_number,
                            const std::string& column_name) {
    if (index == std::numeric_limits<std::size_t>::max()) {
        static const std::string empty;
        return empty;
    }
    if (index >= row.size()) {
        throw std::runtime_error(table_name + ":" + std::to_string(line_number) +
                                 ": missing value for column " + column_name);
    }
    return row[index];
}

std::int64_t parse_i64(const std::string& text,
                       const std::string& table_name,
                       int line_number,
                       const std::string& column_name) {
    if (text.empty()) {
        throw std::runtime_error(table_name + ":" + std::to_string(line_number) +
                                 ": empty integer in column " + column_name);
    }
    std::int64_t value = 0;
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc() || result.ptr != end) {
        throw std::runtime_error(table_name + ":" + std::to_string(line_number) +
                                 ": invalid integer '" + text + "' in column " + column_name);
    }
    return value;
}

std::uint32_t parse_u32(const std::string& text,
                        const std::string& table_name,
                        int line_number,
                        const std::string& column_name) {
    const std::int64_t value = parse_i64(text, table_name, line_number, column_name);
    if (value < 0 || value > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error(table_name + ":" + std::to_string(line_number) +
                                 ": out-of-range count in column " + column_name);
    }
    return static_cast<std::uint32_t>(value);
}

char parse_strand(const std::string& text) {
    if (text.empty() || text == "." || text == "0" || lower_ascii(text) == "none") {
        return '.';
    }
    if (text == "+" || text == "1" || lower_ascii(text) == "plus") {
        return '+';
    }
    if (text == "-" || text == "-1" || lower_ascii(text) == "minus") {
        return '-';
    }
    return text.front();
}

struct StrainTableRow {
    std::string id;
    std::string medium;
    bool has_count = false;
    std::uint32_t count = 0;
};

std::vector<StrainTableRow> load_strains(const std::string& path) {
    TextTable table(path);
    std::vector<std::string> row;
    if (!table.next(&row)) {
        throw std::runtime_error("empty strains file: " + path);
    }
    const std::size_t id_col = find_column(
        row, {"strain_id", "strain", "strain_key", "id"}, path, true);
    const std::size_t medium_col =
        find_column(row, {"medium", "culture_medium", "media", "medium_label", "condition"},
                    path, true);
    const std::size_t count_col = find_column(
        row, {"registered_interval_count", "interval_count", "count", "n_intervals"},
        path, false);
    const int header_line = table.line_number;

    std::vector<StrainTableRow> strains;
    while (table.next(&row)) {
        const int line = table.line_number;
        StrainTableRow value;
        value.id = field_at(row, id_col, path, line, "strain_id");
        value.medium = field_at(row, medium_col, path, line, "medium");
        if (value.id.empty()) {
            table.fail("empty strain_id", line);
        }
        if (count_col != std::numeric_limits<std::size_t>::max()) {
            const std::string& count_text = field_at(row, count_col, path, line, "count");
            if (!count_text.empty()) {
                value.has_count = true;
                value.count = parse_u32(count_text, path, line, "count");
            }
        }
        strains.push_back(std::move(value));
    }
    if (header_line == 0) {
        table.fail("missing header", header_line);
    }
    return strains;
}

std::vector<TargetSet> load_targets(const std::string& path) {
    TextTable table(path);
    std::vector<std::string> row;
    if (!table.next(&row)) {
        throw std::runtime_error("empty targets file: " + path);
    }
    const std::size_t target_col =
        find_column(row, {"target_id", "target_interval_id", "interval_id", "region_id", "id"},
                    path, true);
    const std::size_t medium_col =
        find_column(row, {"medium", "culture_medium", "media", "medium_label", "condition"},
                    path, true);
    const std::size_t condition_col =
        find_column(row, {"condition_version", "medium_condition_version",
                          "culture_condition_version", "medium_version"}, path, true);
    const std::size_t version_col =
        find_column(row, {"target_version", "target_set_version", "version"}, path, true);
    const std::size_t start_col =
        find_column(row, {"start", "begin", "interval_start", "pos_start"}, path, true);
    const std::size_t end_col =
        find_column(row, {"end", "stop", "interval_end", "pos_end"}, path, true);
    const std::size_t strand_col =
        find_column(row, {"strand", "direction", "orientation"}, path, false);

    std::vector<TargetSet> target_sets;
    std::unordered_map<std::string, std::size_t> by_medium;
    while (table.next(&row)) {
        const int line = table.line_number;
        const std::string medium = field_at(row, medium_col, path, line, "medium");
        const std::string condition =
            field_at(row, condition_col, path, line, "condition_version");
        const std::string version = field_at(row, version_col, path, line, "target_version");
        auto found = by_medium.find(medium);
        if (found == by_medium.end()) {
            found = by_medium.emplace(medium, target_sets.size()).first;
            TargetSet set;
            set.medium = medium;
            set.condition_version = condition;
            set.target_version = version;
            target_sets.push_back(std::move(set));
        } else {
            const TargetSet& existing = target_sets[found->second];
            if (existing.condition_version != condition || existing.target_version != version) {
                table.fail("conflicting versions for medium '" + medium + "'", line);
            }
        }

        Interval interval;
        interval.id = field_at(row, target_col, path, line, "target_id");
        interval.start = parse_i64(field_at(row, start_col, path, line, "start"),
                                   path, line, "start");
        interval.end = parse_i64(field_at(row, end_col, path, line, "end"),
                                 path, line, "end");
        interval.strand = parse_strand(field_at(row, strand_col, path, line, "strand"));
        if (interval.id.empty()) {
            table.fail("empty target_id", line);
        }
        if (interval.start > interval.end) {
            table.fail("target start is greater than end", line);
        }
        target_sets[found->second].intervals.push_back(std::move(interval));
    }
    return target_sets;
}

void load_intervals(const std::string& path,
                    std::unordered_map<std::string, std::size_t>* by_id,
                    std::vector<Strain>* strains) {
    TextTable table(path);
    std::vector<std::string> row;
    if (!table.next(&row)) {
        throw std::runtime_error("empty intervals file: " + path);
    }
    const std::size_t strain_col =
        find_column(row, {"strain_id", "strain", "strain_key", "id"}, path, true);
    const std::size_t interval_col =
        find_column(row, {"interval_id", "gene_interval_id", "gene_id", "region_id", "id"},
                    path, false);
    const std::size_t start_col =
        find_column(row, {"start", "begin", "interval_start", "pos_start"}, path, true);
    const std::size_t end_col =
        find_column(row, {"end", "stop", "interval_end", "pos_end"}, path, true);
    const std::size_t strand_col =
        find_column(row, {"strand", "direction", "orientation"}, path, false);

    while (table.next(&row)) {
        const int line = table.line_number;
        const std::string strain_id =
            field_at(row, strain_col, path, line, "strain_id");
        const auto found = by_id->find(strain_id);
        if (found == by_id->end()) {
            table.fail("interval references unknown strain '" + strain_id + "'", line);
        }
        Interval interval;
        if (interval_col == std::numeric_limits<std::size_t>::max()) {
            interval.id = strain_id + "#" +
                          std::to_string((*strains)[found->second].intervals.size() + 1);
        } else {
            interval.id = field_at(row, interval_col, path, line, "interval_id");
        }
        interval.start = parse_i64(field_at(row, start_col, path, line, "start"),
                                   path, line, "start");
        interval.end = parse_i64(field_at(row, end_col, path, line, "end"),
                                 path, line, "end");
        interval.strand = parse_strand(field_at(row, strand_col, path, line, "strand"));
        if (interval.id.empty()) {
            table.fail("empty interval_id", line);
        }
        if (interval.start > interval.end) {
            table.fail("strain interval start is greater than end", line);
        }
        (*strains)[found->second].intervals.push_back(std::move(interval));
    }
}

}  // namespace

Corpus load_corpus(const std::string& strains_path,
                   const std::string& intervals_path,
                   const std::string& targets_path) {
    Corpus corpus;
    corpus.strains_path = strains_path;
    corpus.intervals_path = intervals_path;
    corpus.targets_path = targets_path;
    corpus.target_sets = load_targets(targets_path);

    const std::vector<StrainTableRow> rows = load_strains(strains_path);
    std::unordered_map<std::string, std::size_t> by_id;
    by_id.reserve(rows.size() * 2 + 1);
    corpus.strains.reserve(rows.size());
    for (const StrainTableRow& row : rows) {
        if (!by_id.emplace(row.id, corpus.strains.size()).second) {
            throw std::runtime_error("duplicate strain_id in " + strains_path + ": " + row.id);
        }
        Strain strain;
        strain.id = row.id;
        strain.medium = row.medium;
        strain.declared_interval_count_present = row.has_count;
        strain.declared_interval_count = row.count;
        corpus.strains.push_back(std::move(strain));
    }

    load_intervals(intervals_path, &by_id, &corpus.strains);

    for (const Strain& strain : corpus.strains) {
        if (strain.declared_interval_count_present &&
            strain.declared_interval_count != strain.intervals.size()) {
            std::ostringstream message;
            message << "declared interval count mismatch for strain '" << strain.id
                    << "': declared=" << strain.declared_interval_count
                    << " actual=" << strain.intervals.size();
            throw std::runtime_error(message.str());
        }
    }
    return corpus;
}

}  // namespace strain_screen
