#include "soil_carbon.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <unordered_map>
#include <sys/resource.h>

namespace soil {

namespace {

bool is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

std::string strip_utf8_bom(std::string text) {
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    return text;
}

std::vector<std::string> parse_delimited_line(const std::string& line, char delimiter) {
    std::vector<std::string> fields;
    std::string current;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted) {
            if (c == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') {
                    current.push_back('"');
                    ++i;
                } else {
                    quoted = false;
                }
            } else {
                current.push_back(c);
            }
        } else if (c == '"' && current.empty()) {
            quoted = true;
        } else if (c == delimiter) {
            fields.push_back(trim(current));
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    fields.push_back(trim(current));
    return fields;
}

char detect_delimiter(const std::string& line) {
    char best = ',';
    int best_count = -1;
    for (char candidate : {',', '\t', ';', '|'}) {
        int count = 0;
        bool quoted = false;
        for (char c : line) {
            if (c == '"') quoted = !quoted;
            else if (!quoted && c == candidate) ++count;
        }
        if (count > best_count) {
            best = candidate;
            best_count = count;
        }
    }
    return best;
}

bool any_header_alias(const std::string& key) {
    static const std::vector<std::string> aliases = [] {
        std::vector<std::string> out;
        const char* values[] = {
            "sample_id", "sampleid", "point_id", "pointid", "plot_id", "plotid",
            "layer_id", "layerid", "layer", "stratum", "horizon", "soil_layer",
            "area_weight", "areaw", "weight", "layer_area_weight", "area_fraction",
            "repeat_count", "repeatcount", "repeats", "repeat", "n_repeats",
            "organic_carbon", "organiccarbon", "soc", "oc", "carbon", "value",
            "measurement", "out_of_range", "outofrange", "range_min", "rangemin",
            "range_max", "rangemax", "quantile", "probability", "lower", "upper",
            "分层标识", "土层", "层号", "样点", "样点编号", "面积权重", "层内面积权重",
            "重复次数", "重复测量次数", "有机碳", "有机碳测量值", "测量值", "量程下限", "量程上限"
        };
        for (const char* value : values) out.push_back(normalize_key(value));
        return out;
    }();
    return std::find(aliases.begin(), aliases.end(), key) != aliases.end();
}

bool looks_numeric(const std::string& text) {
    double value = 0.0;
    return parse_double(text, &value);
}

void add_row_from_fields(const std::string& path,
                         std::size_t line_no,
                         const std::string& original,
                         const std::vector<std::string>& headers,
                         const std::vector<std::string>& fields,
                         std::vector<FlatRow>* out) {
    FlatRow row;
    row.source_file = path;
    row.source_line = line_no;
    row.original = original;
    for (std::size_t i = 0; i < headers.size(); ++i) {
        if (headers[i].empty()) continue;
        row.values[headers[i]] = i < fields.size() ? fields[i] : std::string();
    }
    out->push_back(std::move(row));
}

void append_json_row(const Json& value,
                     const std::map<std::string, std::string>& inherited,
                     const std::string& path,
                     std::size_t line_no,
                     std::vector<FlatRow>* out);

bool json_contains_array(const Json& value) {
    if (value.isArray()) return true;
    if (!value.isObject()) return false;
    for (const auto& member : value.members()) {
        if (json_contains_array(member.second)) return true;
    }
    return false;
}

std::string infer_repeat_from_key(const std::string& raw_key) {
    std::string digits;
    const std::string key = normalize_key(raw_key);
    for (char c : key) {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            digits.push_back(c);
        } else if (!digits.empty()) {
            break;
        }
    }
    if (digits == "40" || digits == "400") return digits;
    return {};
}

void append_json_object(const Json& object,
                        std::map<std::string, std::string> inherited,
                        const std::string& path,
                        std::size_t line_no,
                        std::vector<FlatRow>* out) {
    std::vector<std::pair<std::string, Json>> arrays;
    std::vector<std::pair<std::string, Json>> nested_objects;
    for (const auto& member : object.members()) {
        if (member.second.isArray()) {
            arrays.emplace_back(member.first, member.second);
        } else if (member.second.isObject()) {
            if (json_contains_array(member.second)) {
                nested_objects.emplace_back(member.first, member.second);
            } else {
                inherited[normalize_key(member.first)] = member.second.dump(0);
            }
        } else {
            inherited[normalize_key(member.first)] = member.second.scalarString();
        }
    }
    if (arrays.empty() && nested_objects.empty()) {
        FlatRow row;
        row.source_file = path;
        row.source_line = line_no;
        row.values = std::move(inherited);
        out->push_back(std::move(row));
        return;
    }
    for (const auto& array_member : arrays) {
        auto child_inherited = inherited;
        const std::string digits = infer_repeat_from_key(array_member.first);
        if (!digits.empty()) child_inherited["repeatcount"] = digits;
        for (const Json& child : array_member.second.items()) {
            append_json_row(child, child_inherited, path, line_no, out);
        }
    }
    for (const auto& nested : nested_objects) {
        auto child_inherited = inherited;
        const std::string digits = infer_repeat_from_key(nested.first);
        if (!digits.empty()) child_inherited["repeatcount"] = digits;
        append_json_object(nested.second, child_inherited, path, line_no, out);
    }
}

void append_json_row(const Json& value,
                     const std::map<std::string, std::string>& inherited,
                     const std::string& path,
                     std::size_t line_no,
                     std::vector<FlatRow>* out) {
    if (value.isObject()) {
        append_json_object(value, inherited, path, line_no, out);
    } else if (value.isArray()) {
        for (const Json& child : value.items()) append_json_row(child, inherited, path, line_no, out);
    } else {
        FlatRow row;
        row.source_file = path;
        row.source_line = line_no;
        row.values = inherited;
        row.values["value"] = value.scalarString();
        out->push_back(std::move(row));
    }
}

std::vector<FlatRow> read_json_rows(const std::filesystem::path& path) {
    std::vector<FlatRow> rows;
    std::ifstream in(path);
    if (!in) return rows;
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    content = strip_utf8_bom(std::move(content));
    std::string first_non_space;
    for (unsigned char c : content) {
        if (!is_space(c)) {
            first_non_space.push_back(static_cast<char>(c));
            break;
        }
    }
    const bool definitely_jsonl = path.extension() == ".jsonl" || path.extension() == ".ndjson";
    if (definitely_jsonl) {
        std::istringstream stream(content);
        std::string line;
        std::size_t line_no = 0;
        while (std::getline(stream, line)) {
            ++line_no;
            line = trim(strip_utf8_bom(line));
            if (line.empty() || line[0] == '#') continue;
            std::string error;
            Json value = Json::parse(line, &error);
            if (!error.empty()) continue;
            append_json_row(value, {}, path.string(), line_no, &rows);
        }
        return rows;
    }
    std::string error;
    Json root = Json::parse(content, &error);
    if (!error.empty()) {
        // Some ledgers use JSONL despite a .json extension. Fall back to one
        // JSON value per line rather than silently discarding the file.
        std::istringstream stream(content);
        std::string line;
        std::size_t line_no = 0;
        while (std::getline(stream, line)) {
            ++line_no;
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;
            Json value = Json::parse(line, &error);
            if (!error.empty()) continue;
            append_json_row(value, {}, path.string(), line_no, &rows);
        }
        return rows;
    }
    append_json_row(root, {}, path.string(), 1, &rows);
    return rows;
}

std::vector<FlatRow> read_csv_rows(const std::filesystem::path& path) {
    std::vector<FlatRow> rows;
    std::ifstream in(path);
    if (!in) return rows;
    std::string line;
    std::vector<std::string> raw_lines;
    std::size_t line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        line = strip_utf8_bom(line);
        if (trim(line).empty() || trim(line)[0] == '#') continue;
        raw_lines.push_back(line);
    }
    if (raw_lines.empty()) return rows;

    const char delimiter = detect_delimiter(raw_lines.front());
    const auto first_fields = parse_delimited_line(raw_lines.front(), delimiter);
    std::vector<std::string> headers;
    bool has_header = false;
    for (const auto& field : first_fields) {
        const std::string key = normalize_key(field);
        if (any_header_alias(key)) has_header = true;
    }

    std::size_t start = 0;
    if (has_header) {
        for (const auto& field : first_fields) headers.push_back(normalize_key(field));
        start = 1;
    } else {
        std::size_t count = first_fields.size();
        const bool first_numeric = looks_numeric(first_fields[0]);
        const bool second_numeric = count > 1 && looks_numeric(first_fields[1]);
        if (count >= 5 && !first_numeric && !second_numeric) {
            // sample_id,layer_id,area_weight,repeat_count,value
            headers = {"sampleid", "layerid", "areaw", "repeatcount", "value"};
        } else if (count == 4 && !first_numeric) {
            // layer_id,area_weight,repeat_count,value
            headers = {"layerid", "areaw", "repeatcount", "value"};
        } else if (count == 3) {
            // layer_id,repeat_count,value or layer_id,area_weight,value. The
            // parser uses the integer-looking field as repeat count.
            if (looks_numeric(first_fields[1]) && first_fields[1].find('.') == std::string::npos) {
                headers = {"layerid", "repeatcount", "value"};
            } else {
                headers = {"layerid", "areaw", "value"};
            }
        } else {
            for (std::size_t i = 0; i < count; ++i) {
                std::ostringstream key;
                key << "column" << (i + 1);
                headers.push_back(key.str());
            }
            if (count >= 5) {
                headers[0] = "sampleid";
                headers[1] = "layerid";
                headers[2] = "areaw";
                headers[3] = "repeatcount";
                headers[4] = "value";
            } else if (count == 4) {
                headers[0] = "layerid";
                headers[1] = "areaw";
                headers[2] = "repeatcount";
                headers[3] = "value";
            }
        }
    }

    line_no = 0;
    for (const auto& raw : raw_lines) {
        ++line_no;
        if (start == 1 && line_no == 1) continue;
        const auto fields = parse_delimited_line(raw, delimiter);
        add_row_from_fields(path.string(), line_no, raw, headers, fields, &rows);
    }
    return rows;
}

}  // namespace

std::string trim(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() && is_space(static_cast<unsigned char>(text[begin]))) ++begin;
    std::size_t end = text.size();
    while (end > begin && is_space(static_cast<unsigned char>(text[end - 1]))) --end;
    return text.substr(begin, end - begin);
}

std::string lower_ascii(std::string text) {
    for (char& c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u >= 'A' && u <= 'Z') c = static_cast<char>(u - 'A' + 'a');
    }
    return text;
}

std::string normalize_key(const std::string& text) {
    std::string out;
    const std::string lowered = lower_ascii(trim(text));
    for (unsigned char c : lowered) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

bool is_missing(const std::string& text) {
    const std::string value = lower_ascii(trim(text));
    if (value.empty()) return true;
    static const std::vector<std::string> missing = {
        "na", "n/a", "nan", "null", "nil", "none", "missing", "-", "--", "缺失", "无", "空"
    };
    return std::find(missing.begin(), missing.end(), value) != missing.end();
}

bool parse_bool(const std::string& text, bool fallback) {
    const std::string value = lower_ascii(trim(text));
    if (value.empty() || value == "na" || value == "n/a") return fallback;
    if (value == "1" || value == "true" || value == "yes" || value == "y" || value == "是" ||
        value == "超" || value == "out" || value == "out_of_range" || value == "over") {
        return true;
    }
    if (value == "0" || value == "false" || value == "no" || value == "n" || value == "否" ||
        value == "in" || value == "normal" || value == "ok" || value == "valid") {
        return false;
    }
    return fallback;
}

bool parse_double(const std::string& text, double* result) {
    if (!result) return false;
    const std::string value = trim(text);
    if (value.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const double parsed = std::strtod(value.c_str(), &end);
    if (errno == ERANGE || !end || *end != '\0' || !std::isfinite(parsed)) return false;
    *result = parsed;
    return true;
}

bool parse_int64(const std::string& text, std::int64_t* result) {
    if (!result) return false;
    const std::string value = trim(text);
    if (value.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const long long parsed = std::strtoll(value.c_str(), &end, 10);
    if (errno == ERANGE || !end || *end != '\0') return false;
    *result = static_cast<std::int64_t>(parsed);
    return true;
}

std::optional<std::string> get_field(const FlatRow& row,
                                     std::initializer_list<const char*> aliases) {
    for (const char* alias : aliases) {
        const auto it = row.values.find(normalize_key(alias));
        if (it != row.values.end()) {
            if (!is_missing(it->second)) return it->second;
            return std::string();
        }
    }
    return std::nullopt;
}

std::vector<FlatRow> read_flat_rows(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return {};
    if (std::filesystem::is_directory(path)) return read_flat_rows(std::vector<std::filesystem::path>{path});
    const std::string ext = lower_ascii(path.extension().string());
    if (ext == ".json" || ext == ".jsonl" || ext == ".ndjson") return read_json_rows(path);
    if (ext == ".csv" || ext == ".tsv" || ext == ".txt" || ext == ".dat" || ext.empty()) {
        std::ifstream sniff(path);
        std::string line;
        while (std::getline(sniff, line)) {
            line = trim(strip_utf8_bom(line));
            if (line.empty() || line[0] == '#') continue;
            if (line[0] == '{' || line[0] == '[') return read_json_rows(path);
            break;
        }
        return read_csv_rows(path);
    }
    return {};
}

std::vector<FlatRow> read_flat_rows(const std::vector<std::filesystem::path>& paths) {
    std::vector<FlatRow> rows;
    std::vector<std::filesystem::path> expanded;
    for (const auto& path : paths) {
        if (std::filesystem::is_directory(path)) {
            for (const auto& entry : std::filesystem::directory_iterator(path)) {
                if (entry.is_regular_file()) expanded.push_back(entry.path());
            }
        } else {
            expanded.push_back(path);
        }
    }
    std::sort(expanded.begin(), expanded.end());
    for (const auto& path : expanded) {
        auto part = read_flat_rows(path);
        rows.insert(rows.end(), std::make_move_iterator(part.begin()), std::make_move_iterator(part.end()));
    }
    return rows;
}

std::vector<std::filesystem::path> discover_inputs(const std::filesystem::path& root,
                                                   bool reference) {
    std::vector<std::filesystem::path> candidates;
    std::vector<std::filesystem::path> roots = {root};
    for (const char* sub : {"data", "input", "inputs", "examples", "samples"}) {
        const auto path = root / sub;
        if (std::filesystem::is_directory(path)) roots.push_back(path);
    }
    auto classify = [](const std::filesystem::path& path, bool want_reference) {
        const std::string name = lower_ascii(path.filename().string());
        const bool ref_token = name.find("reference") != std::string::npos ||
                               name.find("golden") != std::string::npos ||
                               name.find("truth") != std::string::npos ||
                               name.find("repeat_ref") != std::string::npos ||
                               name.find("experiment") != std::string::npos ||
                               name.find("参考") != std::string::npos ||
                               name.find("复核") != std::string::npos ||
                               name.find("重复实验") != std::string::npos;
        const bool sample_token = name.find("ledger") != std::string::npos ||
                                  name.find("sample") != std::string::npos ||
                                  name.find("point") != std::string::npos ||
                                  name.find("soil") != std::string::npos ||
                                  name.find("carbon") != std::string::npos ||
                                  name.find("observation") != std::string::npos ||
                                  name.find("样点") != std::string::npos ||
                                  name.find("台账") != std::string::npos;
        return want_reference ? ref_token : (sample_token && !ref_token);
    };
    for (const auto& dir : roots) {
        if (!std::filesystem::is_directory(dir)) continue;
        for (const auto& entry : std::filesystem::directory_iterator(dir)) {
            if (!entry.is_regular_file()) continue;
            const std::string ext = lower_ascii(entry.path().extension().string());
            if (ext != ".csv" && ext != ".tsv" && ext != ".txt" && ext != ".json" &&
                ext != ".jsonl" && ext != ".ndjson" && ext != ".dat") {
                continue;
            }
            if (classify(entry.path(), reference)) candidates.push_back(entry.path());
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    return candidates;
}

double elapsed_now_seconds() {
    using clock = std::chrono::steady_clock;
    static const clock::time_point start = clock::now();
    return std::chrono::duration<double>(clock::now() - start).count();
}

long current_peak_rss_kib() {
    long value = 0;
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmHWM:", 0) == 0) {
            std::istringstream stream(line.substr(6));
            stream >> value;
            break;
        }
    }
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        const long ru = usage.ru_maxrss;
        if (ru > value) value = ru;
    }
    return value;
}

}  // namespace soil
