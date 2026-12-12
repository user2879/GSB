#include "calbatch/ledger.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace calbatch {

uint64_t Ledger::expectedStationRecords(uint32_t station_id) const {
    uint64_t total = 0;
    for (const auto& entry : rows) {
        if (entry.first.station_id == station_id) total += entry.second.expected_records;
    }
    return total;
}

std::size_t Ledger::stationCount() const {
    std::vector<uint32_t> stations;
    for (const auto& entry : rows) {
        if (std::find(stations.begin(), stations.end(), entry.first.station_id) == stations.end()) {
            stations.push_back(entry.first.station_id);
        }
    }
    return stations.size();
}

std::vector<std::string> splitDelimitedLine(const std::string& line, char delimiter) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        char ch = line[i];
        if (ch == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
                field.push_back('"');
                ++i;
            } else {
                quoted = !quoted;
            }
            continue;
        }
        if (ch == delimiter && !quoted) {
            fields.push_back(field);
            field.clear();
            continue;
        }
        field.push_back(ch);
    }
    fields.push_back(field);
    return fields;
}

std::string normalizeColumnName(std::string value) {
    std::string result;
    result.reserve(value.size());
    for (std::size_t i = 0; i < value.size();) {
        unsigned char ch = static_cast<unsigned char>(value[i]);
        if (ch == 0xEF && i + 2 < value.size() &&
            static_cast<unsigned char>(value[i + 1]) == 0xBC &&
            static_cast<unsigned char>(value[i + 2]) == 0x9A) {
            i += 3;
            continue;
        }
        if (std::isspace(ch) || ch == '_' || ch == '-' || ch == '.' || ch == ':') {
            ++i;
            continue;
        }
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<unsigned char>(ch - 'A' + 'a');
        result.push_back(static_cast<char>(ch));
        ++i;
    }
    return result;
}

static std::string trimCopy(std::string value) {
    auto isSpace = [](unsigned char ch) { return std::isspace(ch) != 0; };
    while (!value.empty() && isSpace(static_cast<unsigned char>(value.front()))) value.erase(value.begin());
    while (!value.empty() && isSpace(static_cast<unsigned char>(value.back()))) value.pop_back();
    if (value.size() >= 3 &&
        static_cast<unsigned char>(value[0]) == 0xEF &&
        static_cast<unsigned char>(value[1]) == 0xBB &&
        static_cast<unsigned char>(value[2]) == 0xBF) {
        value.erase(0, 3);
    }
    return value;
}

uint32_t parseIdentifier(const std::string& value, int line_number, const std::string& column) {
    std::string text = trimCopy(value);
    std::string digits;
    for (char ch : text) {
        if (ch >= '0' && ch <= '9') digits.push_back(ch);
    }
    if (digits.empty()) {
        throw std::runtime_error("登记清单第 " + std::to_string(line_number) + " 行 " + column +
                                 " 缺少数字编号: " + text);
    }
    try {
        unsigned long long parsed = std::stoull(digits);
        if (parsed > std::numeric_limits<uint32_t>::max()) {
            throw std::overflow_error("too large");
        }
        return static_cast<uint32_t>(parsed);
    } catch (const std::exception&) {
        throw std::runtime_error("登记清单第 " + std::to_string(line_number) + " 行 " + column +
                                 " 编号超出 uint32: " + text);
    }
}

uint64_t parseCount(const std::string& value, int line_number, const std::string& column) {
    std::string text = trimCopy(value);
    if (text.empty()) {
        throw std::runtime_error("登记清单第 " + std::to_string(line_number) + " 行 " + column + " 为空");
    }
    try {
        std::size_t used = 0;
        unsigned long long parsed = std::stoull(text, &used, 10);
        while (used < text.size() && std::isspace(static_cast<unsigned char>(text[used]))) ++used;
        if (used != text.size()) throw std::invalid_argument("trailing characters");
        return static_cast<uint64_t>(parsed);
    } catch (const std::exception&) {
        throw std::runtime_error("登记清单第 " + std::to_string(line_number) + " 行 " + column +
                                 " 不是非负整数: " + text);
    }
}

double parseFiniteDouble(const std::string& value, int line_number, const std::string& column) {
    std::string text = trimCopy(value);
    if (text.empty()) {
        throw std::runtime_error("登记清单第 " + std::to_string(line_number) + " 行 " + column + " 为空");
    }
    try {
        std::size_t used = 0;
        double parsed = std::stod(text, &used);
        while (used < text.size() && std::isspace(static_cast<unsigned char>(text[used]))) ++used;
        if (used != text.size()) throw std::invalid_argument("trailing characters");
        if (!std::isfinite(parsed)) throw std::domain_error("non-finite");
        return parsed;
    } catch (const std::exception&) {
        throw std::runtime_error("登记清单第 " + std::to_string(line_number) + " 行 " + column +
                                 " 不是有限数值: " + text);
    }
}

static int findColumn(const std::vector<std::string>& header, const std::vector<std::string>& names) {
    for (std::size_t i = 0; i < header.size(); ++i) {
        std::string normalized = normalizeColumnName(header[i]);
        for (const std::string& name : names) {
            if (normalized == normalizeColumnName(name)) return static_cast<int>(i);
        }
    }
    return -1;
}

static char detectDelimiter(const std::string& line) {
    if (line.find('\t') != std::string::npos) return '\t';
    if (line.find(',') != std::string::npos) return ',';
    if (line.find(';') != std::string::npos) return ';';
    if (line.find('|') != std::string::npos) return '|';
    return ' ';
}

Ledger loadLedger(const std::string& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("无法打开登记清单: " + path);

    Ledger ledger;
    ledger.source_path = path;
    std::string line;
    int line_number = 0;
    std::vector<std::string> header;
    char delimiter = '\t';
    int station_col = -1;
    int batch_col = -1;
    int count_col = -1;
    int over_col = -1;
    int lower_col = -1;
    int upper_col = -1;
    bool header_resolved = false;

    const std::vector<std::string> station_names = {
        "station_id", "stationid", "station", "stationcode", "stationno", "stationnumber",
        "采样站", "站点编号", "站点号", "站号", "站编号", "站点", "采样站点"
    };
    const std::vector<std::string> batch_names = {
        "batch_id", "batchid", "batch", "batchno", "batchnumber", "batchcode",
        "批次编号", "批次号", "批次", "批号"
    };
    const std::vector<std::string> count_names = {
        "expected_records", "expectedrecordcount", "expectedrecords", "record_count",
        "recordcount", "expected_count", "expectedcount", "received_count", "count", "records",
        "登记条数", "登记记录数", "应到条数", "应有条数", "实收条数", "记录数", "条数"
    };
    const std::vector<std::string> over_names = {
        "expected_over_limit", "expectedoverlimit", "expectedoverlimitcount",
        "over_limit_count", "overlimitcount", "over_limit_records", "overlimitrecords",
        "over_limit", "overlimit", "超限计数", "超限条数", "超限记录数", "超限数"
    };
    const std::vector<std::string> lower_names = {
        "lower_limit", "lowerlimit", "lowerbound", "lower", "min_value", "minimum",
        "下限", "下限值", "最小限值"
    };
    const std::vector<std::string> upper_names = {
        "upper_limit", "upperlimit", "upperbound", "upper", "max_value", "maximum",
        "上限", "上限值", "最大限值"
    };

    while (std::getline(input, line)) {
        ++line_number;
        std::string trimmed = trimCopy(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        if (!line.empty() && line.back() == '\r') line.pop_back();

        if (!header_resolved) {
            delimiter = detectDelimiter(line);
            header = splitDelimitedLine(line, delimiter);
            for (std::string& field : header) field = trimCopy(field);
            station_col = findColumn(header, station_names);
            batch_col = findColumn(header, batch_names);
            count_col = findColumn(header, count_names);
            over_col = findColumn(header, over_names);
            lower_col = findColumn(header, lower_names);
            upper_col = findColumn(header, upper_names);

            bool looks_like_header = station_col >= 0 || batch_col >= 0 || count_col >= 0;
            if (looks_like_header) {
                if (station_col < 0 || batch_col < 0 || count_col < 0) {
                    throw std::runtime_error("登记清单表头缺少 station/batch/count 列，第 " +
                                             std::to_string(line_number) + " 行");
                }
                header_resolved = true;
                continue;
            }

            header_resolved = true;
            station_col = 0;
            batch_col = 1;
            count_col = 2;
            over_col = 3;
            lower_col = 4;
            upper_col = 5;
            if (delimiter == ' ') {
                std::istringstream probe(line);
                std::string token;
                header.clear();
                while (probe >> token) header.push_back(token);
            }
        }

        std::vector<std::string> fields = splitDelimitedLine(line, delimiter);
        if (delimiter == ' ') {
            std::istringstream probe(line);
            std::string token;
            fields.clear();
            while (probe >> token) fields.push_back(token);
        }
        for (std::string& field : fields) field = trimCopy(field);

        auto fieldAt = [&](int column) -> std::string {
            if (column < 0 || static_cast<std::size_t>(column) >= fields.size()) return "";
            return fields[static_cast<std::size_t>(column)];
        };

        ManifestRow row;
        row.source_line = line_number;
        row.key.station_id = parseIdentifier(fieldAt(station_col), line_number, "station_id");
        row.key.batch_id = parseIdentifier(fieldAt(batch_col), line_number, "batch_id");
        row.expected_records = parseCount(fieldAt(count_col), line_number, "expected_records");
        if (over_col >= 0 && !fieldAt(over_col).empty()) {
            row.expected_over_limit = parseCount(fieldAt(over_col), line_number, "expected_over_limit");
        }
        if (lower_col >= 0 && !fieldAt(lower_col).empty() && upper_col >= 0 && !fieldAt(upper_col).empty()) {
            row.lower_limit = parseFiniteDouble(fieldAt(lower_col), line_number, "lower_limit");
            row.upper_limit = parseFiniteDouble(fieldAt(upper_col), line_number, "upper_limit");
            if (row.lower_limit >= row.upper_limit) {
                throw std::runtime_error("登记清单第 " + std::to_string(line_number) + " 行限值顺序错误");
            }
            row.has_limits = true;
        }

        if (ledger.rows.find(row.key) != ledger.rows.end()) {
            throw std::runtime_error("登记清单存在重复站批键: station=" +
                                     std::to_string(row.key.station_id) + " batch=" +
                                     std::to_string(row.key.batch_id));
        }
        ledger.rows.emplace(row.key, row);
    }

    if (ledger.rows.empty()) throw std::runtime_error("登记清单没有有效数据行: " + path);
    return ledger;
}

} // namespace calbatch
