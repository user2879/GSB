#include "cosmic/cosmic.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace cosmic {
namespace {

bool is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\f' || c == '\v';
}

std::string_view trim_view(std::string_view text) {
    while (!text.empty() && is_space(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_space(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return text;
}

void append_utf8(std::string& out, unsigned int code) {
    if (code <= 0x7f) {
        out.push_back(static_cast<char>(code));
    } else if (code <= 0x7ff) {
        out.push_back(static_cast<char>(0xc0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    } else if (code <= 0xffff) {
        out.push_back(static_cast<char>(0xe0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xf0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    }
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool decode_json_at(std::string_view input, std::size_t& pos, std::string& out,
                    std::string& error) {
    if (pos >= input.size() || input[pos] != '"') {
        error = "expected JSON string";
        return false;
    }
    ++pos;
    while (pos < input.size()) {
        char c = input[pos++];
        if (c == '"') return true;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (pos >= input.size()) {
            error = "unterminated JSON escape";
            return false;
        }
        char esc = input[pos++];
        switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
            if (pos + 4 > input.size()) {
                error = "short unicode escape";
                return false;
            }
            unsigned int code = 0;
            for (int i = 0; i < 4; ++i) {
                int v = hex_value(input[pos++]);
                if (v < 0) {
                    error = "bad unicode escape";
                    return false;
                }
                code = (code << 4) | static_cast<unsigned int>(v);
            }
            if (code >= 0xd800 && code <= 0xdbff && pos + 6 <= input.size() &&
                input[pos] == '\\' && input[pos + 1] == 'u') {
                pos += 2;
                unsigned int low = 0;
                for (int i = 0; i < 4; ++i) {
                    int v = hex_value(input[pos++]);
                    if (v < 0) {
                        error = "bad low surrogate";
                        return false;
                    }
                    low = (low << 4) | static_cast<unsigned int>(v);
                }
                if (low >= 0xdc00 && low <= 0xdfff) {
                    code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
                }
            }
            append_utf8(out, code);
            break;
        }
        default:
            error = "unknown JSON escape";
            return false;
        }
    }
    error = "unterminated JSON string";
    return false;
}

void skip_space(std::string_view input, std::size_t& pos) {
    while (pos < input.size() && is_space(static_cast<unsigned char>(input[pos]))) {
        ++pos;
    }
}

bool parse_decimal_text(std::string_view text, long double& value,
                        bool& fractional, std::string_view& consumed_suffix) {
    std::string copy(text);
    char* end = nullptr;
    errno = 0;
    value = std::strtold(copy.c_str(), &end);
    if (end == copy.c_str() || errno == ERANGE || !std::isfinite(value)) {
        return false;
    }
    std::size_t consumed = static_cast<std::size_t>(end - copy.c_str());
    std::string_view rest(copy);
    rest.remove_prefix(consumed);
    while (!rest.empty() && is_space(static_cast<unsigned char>(rest.front()))) {
        rest.remove_prefix(1);
    }
    if (!rest.empty()) {
        unsigned char c = static_cast<unsigned char>(rest.front());
        if (!std::isalpha(c) && c < 0x80) return false;
    }
    consumed_suffix = rest;
    std::string_view numeric(text);
    std::size_t dot = numeric.find('.');
    fractional = false;
    if (dot != std::string_view::npos) {
        for (std::size_t i = dot + 1; i < numeric.size(); ++i) {
            char c = numeric[i];
            if (!std::isdigit(static_cast<unsigned char>(c))) break;
            if (c != '0') fractional = true;
        }
    }
    return true;
}

int64_t days_from_civil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 +
                         day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

bool parse_fixed_int(std::string_view text, std::size_t begin, std::size_t len,
                     int& value) {
    if (begin + len > text.size()) return false;
    int out = 0;
    for (std::size_t i = 0; i < len; ++i) {
        char c = text[begin + i];
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        out = out * 10 + (c - '0');
    }
    value = out;
    return true;
}

ParsedTime parse_iso(std::string_view s) {
    ParsedTime result;
    std::string_view date = s;
    std::string_view time;
    std::size_t sep = s.find_first_of("Tt ");
    if (sep != std::string_view::npos) {
        date = s.substr(0, sep);
        time = s.substr(sep + 1);
    }
    char date_sep = '-';
    if (date.find('/') != std::string_view::npos) date_sep = '/';
    std::size_t p1 = date.find(date_sep);
    if (p1 == std::string_view::npos) return result;
    std::size_t p2 = date.find(date_sep, p1 + 1);
    if (p2 == std::string_view::npos) return result;
    int year = 0, month = 0, day = 0;
    if (!parse_fixed_int(date, 0, p1, year) ||
        !parse_fixed_int(date, p1 + 1, p2 - p1 - 1, month) ||
        !parse_fixed_int(date, p2 + 1, date.size() - p2 - 1, day)) {
        return result;
    }
    if (year < 1970 || month < 1 || month > 12 || day < 1 || day > 31) {
        return result;
    }
    int hour = 0, minute = 0, second = 0;
    int64_t fraction_ns = 0;
    bool fractional = false;
    if (!time.empty()) {
        std::size_t zpos = time.find_first_of("Zz+-", 1);
        std::string_view clock = zpos == std::string_view::npos ? time : time.substr(0, zpos);
        std::size_t c1 = clock.find(':');
        if (c1 == std::string_view::npos) return result;
        std::size_t c2 = clock.find(':', c1 + 1);
        if (c2 == std::string_view::npos) return result;
        if (!parse_fixed_int(clock, 0, c1, hour) ||
            !parse_fixed_int(clock, c1 + 1, c2 - c1 - 1, minute)) {
            return result;
        }
        std::string_view secpart = clock.substr(c2 + 1);
        std::size_t dot = secpart.find('.');
        std::string_view sec_digits = dot == std::string_view::npos ? secpart : secpart.substr(0, dot);
        if (!parse_fixed_int(sec_digits, 0, sec_digits.size(), second)) return result;
        if (dot != std::string_view::npos) {
            std::string_view frac = secpart.substr(dot + 1);
            if (frac.empty()) return result;
            int scale = 100000000;
            for (std::size_t i = 0; i < frac.size() && i < 9; ++i) {
                char c = frac[i];
                if (!std::isdigit(static_cast<unsigned char>(c))) return result;
                int digit = c - '0';
                fraction_ns += static_cast<int64_t>(digit) * scale;
                if (digit != 0) fractional = true;
                scale /= 10;
            }
        }
        int64_t tz_seconds = 0;
        if (zpos != std::string_view::npos) {
            std::string_view zone = time.substr(zpos);
            if (zone.size() > 1 && (zone.front() == '+' || zone.front() == '-')) {
                int tzh = 0, tzm = 0;
                if (zone.size() < 6 || zone[3] != ':' ||
                    !parse_fixed_int(zone, 1, 2, tzh) ||
                    !parse_fixed_int(zone, 4, 2, tzm)) {
                    return result;
                }
                tz_seconds = (tzh * 3600LL + tzm * 60LL) *
                             (zone.front() == '+' ? 1 : -1);
            }
        }
        if (hour < 0 || hour > 23 || minute < 0 || minute > 59 ||
            second < 0 || second > 60) {
            return result;
        }
        int64_t days = days_from_civil(year, static_cast<unsigned>(month),
                                       static_cast<unsigned>(day));
        int64_t seconds = days * 86400LL + hour * 3600LL + minute * 60LL +
                          second - tz_seconds;
        result.ns = seconds * kNsPerSecond + fraction_ns;
    } else {
        int64_t days = days_from_civil(year, static_cast<unsigned>(month),
                                       static_cast<unsigned>(day));
        result.ns = days * 86400LL * kNsPerSecond;
    }
    result.ok = true;
    result.fractional = fractional;
    return result;
}

} // namespace

std::string trim(std::string_view text) {
    return std::string(trim_view(text));
}

std::string lower_ascii(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x80) c = static_cast<char>(std::tolower(u));
    }
    return out;
}

std::string normalize_key(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xef &&
        static_cast<unsigned char>(text[1]) == 0xbb &&
        static_cast<unsigned char>(text[2]) == 0xbf) {
        i = 3;
    }
    for (; i < text.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

ParsedTime parse_time(std::string_view input) {
    std::string_view s = trim_view(input);
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                          (s.front() == '\'' && s.back() == '\''))) {
        s.remove_prefix(1);
        s.remove_suffix(1);
        s = trim_view(s);
    }
    if (s.empty()) return {};
    bool has_date_sep = s.find('-') != std::string_view::npos ||
                        s.find('/') != std::string_view::npos;
    bool has_colon = s.find(':') != std::string_view::npos;
    if (has_date_sep || has_colon) {
        return parse_iso(s);
    }
    long double value = 0;
    bool fractional = false;
    std::string_view suffix;
    if (!parse_decimal_text(s, value, fractional, suffix)) return {};
    if (suffix.size() > 1) return {};
    if (!suffix.empty() && (suffix.front() == 'm' || suffix.front() == 'M')) {
        value *= 60.0L;
    }
    long double ns = value * static_cast<long double>(kNsPerSecond);
    if (ns > static_cast<long double>(std::numeric_limits<int64_t>::max()) ||
        ns < static_cast<long double>(std::numeric_limits<int64_t>::min())) {
        return {};
    }
    ParsedTime result;
    result.ns = static_cast<int64_t>(std::llround(ns));
    result.ok = true;
    result.fractional = fractional || (result.ns % kNsPerSecond != 0);
    return result;
}

std::string format_seconds(int64_t ns) {
    std::ostringstream out;
    out.setf(std::ios::fixed);
    out << std::setprecision(9)
        << static_cast<long double>(ns) / static_cast<long double>(kNsPerSecond);
    std::string s = out.str();
    while (s.size() > 1 && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

std::string format_interval_seconds(int64_t begin_ns, int64_t end_ns) {
    return "[" + format_seconds(begin_ns) + ", " + format_seconds(end_ns) + ")";
}

double relative_difference(double value, double reference) {
    if (!std::isfinite(value) || !std::isfinite(reference)) {
        return std::numeric_limits<double>::infinity();
    }
    double denom = std::max(std::abs(reference), 1e-12);
    return std::abs(value - reference) / denom;
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    static const char* hex = "0123456789abcdef";
    for (unsigned char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out.push_back(hex[(c >> 4) & 0xf]);
                out.push_back(hex[c & 0xf]);
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    return out;
}

std::string csv_escape(std::string_view text) {
    bool quote = false;
    for (char c : text) {
        if (c == ',' || c == '"' || c == '\n' || c == '\r' || c == '\t') {
            quote = true;
            break;
        }
    }
    if (!quote) return std::string(text);
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (char c : text) {
        if (c == '"') out.push_back('"');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

std::vector<std::string> split_delimited(std::string_view line, char delimiter) {
    std::vector<std::string> fields;
    std::string current;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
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
        } else if (c == '"') {
            quoted = true;
        } else if (c == delimiter) {
            fields.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    fields.push_back(current);
    return fields;
}

std::vector<std::pair<std::string, std::string>> parse_flat_json(std::string_view line) {
    std::vector<std::pair<std::string, std::string>> out;
    std::string error;
    std::size_t pos = 0;
    skip_space(line, pos);
    if (pos >= line.size() || line[pos] != '{') {
        error = "not a JSON object";
        return out;
    }
    ++pos;
    while (true) {
        skip_space(line, pos);
        if (pos >= line.size()) return {};
        if (line[pos] == '}') break;
        std::string key;
        if (!decode_json_at(line, pos, key, error)) return {};
        skip_space(line, pos);
        if (pos >= line.size() || line[pos] != ':') return {};
        ++pos;
        skip_space(line, pos);
        std::string value;
        if (pos < line.size() && line[pos] == '"') {
            if (!decode_json_at(line, pos, value, error)) return {};
        } else if (pos < line.size() && line[pos] == '{') {
            int depth = 0;
            std::size_t begin = pos;
            do {
                if (line[pos] == '{') ++depth;
                else if (line[pos] == '}') --depth;
                ++pos;
            } while (pos < line.size() && depth > 0);
            value = std::string(line.substr(begin, pos - begin));
        } else if (pos < line.size() && line[pos] == '[') {
            int depth = 0;
            std::size_t begin = pos;
            do {
                if (line[pos] == '[') ++depth;
                else if (line[pos] == ']') --depth;
                ++pos;
            } while (pos < line.size() && depth > 0);
            value = std::string(line.substr(begin, pos - begin));
        } else {
            std::size_t begin = pos;
            while (pos < line.size() && line[pos] != ',' && line[pos] != '}') ++pos;
            value = trim(line.substr(begin, pos - begin));
            if (value == "null") value.clear();
        }
        out.emplace_back(std::move(key), std::move(value));
        skip_space(line, pos);
        if (pos >= line.size()) return {};
        if (line[pos] == ',') {
            ++pos;
            continue;
        }
        if (line[pos] == '}') break;
        return {};
    }
    return out;
}

TableReader::TableReader(const std::string& path) : path_(path) {
    ok_ = init();
}

bool TableReader::init() {
    input_.open(path_, std::ios::binary);
    if (!input_) {
        error_ = "cannot open " + path_;
        return false;
    }
    std::string first;
    std::size_t save = 0;
    while (std::getline(input_, first)) {
        ++line_number_;
        std::string_view view(first);
        view = trim_view(view);
        if (!view.empty() && view.front() != '#') break;
        save = static_cast<std::size_t>(input_.tellg());
        (void)save;
        first.clear();
    }
    if (first.empty()) {
        error_ = "empty table " + path_;
        return false;
    }
    std::string_view first_view = trim_view(first);
    if (!first_view.empty() && first_view.front() == '{') {
        mode_ = DelimitedMode::JsonLines;
        auto fields = parse_flat_json(first_view);
        if (fields.empty()) {
            error_ = "invalid first JSON object in " + path_;
            return false;
        }
        for (auto& [key, value] : fields) {
            (void)value;
            std::string norm = normalize_key(key);
            auto it = json_index_.find(norm);
            if (it == json_index_.end()) {
                json_index_[norm] = header_.size();
                header_.push_back(key);
            }
        }
        pending_line_ = first;
        initialized_ = true;
        return true;
    }
    std::size_t commas = 0, tabs = 0, semis = 0, pipes = 0;
    bool quoted = false;
    for (char c : first_view) {
        if (c == '"') quoted = !quoted;
        if (quoted) continue;
        if (c == ',') ++commas;
        else if (c == '\t') ++tabs;
        else if (c == ';') ++semis;
        else if (c == '|') ++pipes;
    }
    delimiter_ = ',';
    std::size_t best = commas;
    if (tabs > best) { best = tabs; delimiter_ = '\t'; }
    if (semis > best) { best = semis; delimiter_ = ';'; }
    if (pipes > best) { best = pipes; delimiter_ = '|'; }
    if (best == 0) {
        error_ = "no supported delimiter in " + path_;
        return false;
    }
    header_ = split_delimited(first_view, delimiter_);
    if (!header_.empty() && header_.front().size() >= 3 &&
        static_cast<unsigned char>(header_.front()[0]) == 0xef &&
        static_cast<unsigned char>(header_.front()[1]) == 0xbb &&
        static_cast<unsigned char>(header_.front()[2]) == 0xbf) {
        header_.front().erase(0, 3);
    }
    initialized_ = true;
    return true;
}

bool TableReader::next(std::vector<std::string>& row) {
    row.clear();
    if (!initialized_ || !input_) return false;
    std::string line;
    while (true) {
        if (!pending_line_.empty()) {
            line.swap(pending_line_);
        } else {
            if (!std::getline(input_, line)) break;
        }
        ++line_number_;
        std::string_view view = trim_view(line);
        if (view.empty() || view.front() == '#') continue;
        bool ok = mode_ == DelimitedMode::Delimited
                      ? parse_delimited_row(view, row)
                      : parse_json_row(view, row);
        if (!ok) {
            error_ = "cannot parse line " + std::to_string(line_number_) +
                     " of " + path_;
            row.clear();
            return false;
        }
        return true;
    }
    return false;
}

bool TableReader::parse_delimited_row(std::string_view line,
                                      std::vector<std::string>& row) {
    row = split_delimited(line, delimiter_);
    if (header_.empty()) return false;
    if (row.size() < header_.size()) row.resize(header_.size());
    return true;
}

bool TableReader::parse_json_row(std::string_view line,
                                 std::vector<std::string>& row) {
    auto fields = parse_flat_json(line);
    if (fields.empty()) return false;
    row.assign(header_.size(), std::string());
    for (auto& [key, value] : fields) {
        auto it = json_index_.find(normalize_key(key));
        if (it != json_index_.end()) row[it->second] = std::move(value);
    }
    return true;
}

int find_column(const std::vector<std::string>& header,
                const std::vector<std::string>& aliases) {
    for (std::size_t i = 0; i < header.size(); ++i) {
        std::string norm = normalize_key(header[i]);
        for (const auto& alias : aliases) {
            if (norm == normalize_key(alias)) return static_cast<int>(i);
        }
    }
    return -1;
}

} // namespace cosmic
