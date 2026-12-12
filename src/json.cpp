#include "soil_carbon.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace soil {

Json::Json() = default;
Json::Json(bool value) : type_(Type::Bool), bool_(value) {}
Json::Json(double value) : type_(Type::Number), number_(value) {}
Json::Json(std::string value) : type_(Type::String), string_(std::move(value)) {}

Json Json::array() {
    Json value;
    value.type_ = Type::Array;
    return value;
}

Json Json::object() {
    Json value;
    value.type_ = Type::Object;
    return value;
}

bool Json::asBool(bool fallback) const {
    if (type_ == Type::Bool) return bool_;
    if (type_ == Type::Number) return number_ != 0.0;
    if (type_ == Type::String) return parse_bool(string_, fallback);
    return fallback;
}

double Json::asNumber(double fallback) const {
    if (type_ == Type::Number) return number_;
    if (type_ == Type::String) {
        double result = 0.0;
        return parse_double(string_, &result) ? result : fallback;
    }
    return fallback;
}

const std::string& Json::asString() const {
    static const std::string empty;
    return type_ == Type::String ? string_ : empty;
}

std::string Json::scalarString() const {
    switch (type_) {
        case Type::Null:
            return {};
        case Type::Bool:
            return bool_ ? "true" : "false";
        case Type::Number: {
            std::ostringstream out;
            out.imbue(std::locale::classic());
            out << std::setprecision(17) << number_;
            return out.str();
        }
        case Type::String:
            return string_;
        default:
            return dump(0);
    }
}

void Json::push(Json value) {
    if (type_ != Type::Array) {
        type_ = Type::Array;
        array_.clear();
    }
    array_.push_back(std::move(value));
}

void Json::set(std::string key, Json value) {
    if (type_ != Type::Object) {
        type_ = Type::Object;
        object_.clear();
    }
    for (auto& item : object_) {
        if (item.first == key) {
            item.second = std::move(value);
            return;
        }
    }
    object_.emplace_back(std::move(key), std::move(value));
}

const Json* Json::find(const std::string& key) const {
    if (type_ != Type::Object) return nullptr;
    const std::string wanted = normalize_key(key);
    for (const auto& item : object_) {
        if (normalize_key(item.first) == wanted) return &item.second;
    }
    return nullptr;
}

namespace {

struct Parser {
    const std::string& text;
    std::size_t pos = 0;
    std::string error;

    explicit Parser(const std::string& input) : text(input) {}

    void skip() {
        while (pos < text.size()) {
            const unsigned char c = static_cast<unsigned char>(text[pos]);
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
            } else {
                break;
            }
        }
    }

    bool fail(const std::string& message) {
        if (error.empty()) {
            error = message + " at byte " + std::to_string(pos);
        }
        return false;
    }

    bool consume(char c) {
        skip();
        if (pos < text.size() && text[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }

    bool parseString(std::string* out) {
        skip();
        if (pos >= text.size() || text[pos] != '"') return fail("expected string");
        ++pos;
        out->clear();
        while (pos < text.size()) {
            unsigned char c = static_cast<unsigned char>(text[pos++]);
            if (c == '"') return true;
            if (c != '\\') {
                out->push_back(static_cast<char>(c));
                continue;
            }
            if (pos >= text.size()) return fail("unterminated escape");
            char esc = text[pos++];
            switch (esc) {
                case '"': out->push_back('"'); break;
                case '\\': out->push_back('\\'); break;
                case '/': out->push_back('/'); break;
                case 'b': out->push_back('\b'); break;
                case 'f': out->push_back('\f'); break;
                case 'n': out->push_back('\n'); break;
                case 'r': out->push_back('\r'); break;
                case 't': out->push_back('\t'); break;
                case 'u': {
                    if (pos + 4 > text.size()) return fail("short unicode escape");
                    auto hex = [](char h) -> int {
                        if (h >= '0' && h <= '9') return h - '0';
                        if (h >= 'a' && h <= 'f') return h - 'a' + 10;
                        if (h >= 'A' && h <= 'F') return h - 'A' + 10;
                        return -1;
                    };
                    int code = 0;
                    for (int i = 0; i < 4; ++i) {
                        int v = hex(text[pos++]);
                        if (v < 0) return fail("invalid unicode escape");
                        code = code * 16 + v;
                    }
                    if (code >= 0xD800 && code <= 0xDBFF && pos + 6 <= text.size() &&
                        text[pos] == '\\' && text[pos + 1] == 'u') {
                        pos += 2;
                        int low = 0;
                        for (int i = 0; i < 4; ++i) {
                            int v = hex(text[pos++]);
                            if (v < 0) return fail("invalid low surrogate");
                            low = low * 16 + v;
                        }
                        if (low >= 0xDC00 && low <= 0xDFFF) {
                            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                        }
                    }
                    if (code <= 0x7F) {
                        out->push_back(static_cast<char>(code));
                    } else if (code <= 0x7FF) {
                        out->push_back(static_cast<char>(0xC0 | (code >> 6)));
                        out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    } else if (code <= 0xFFFF) {
                        out->push_back(static_cast<char>(0xE0 | (code >> 12)));
                        out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                        out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    } else {
                        out->push_back(static_cast<char>(0xF0 | (code >> 18)));
                        out->push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
                        out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                        out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    }
                    break;
                }
                default:
                    return fail("invalid escape");
            }
        }
        return fail("unterminated string");
    }

    bool parseNumber(double* value) {
        skip();
        const std::size_t start = pos;
        if (pos < text.size() && (text[pos] == '-' || text[pos] == '+')) ++pos;
        bool digits = false;
        while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) {
            ++pos;
            digits = true;
        }
        if (pos < text.size() && text[pos] == '.') {
            ++pos;
            while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) {
                ++pos;
                digits = true;
            }
        }
        if (digits && pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
            ++pos;
            if (pos < text.size() && (text[pos] == '-' || text[pos] == '+')) ++pos;
            bool exp_digits = false;
            while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) {
                ++pos;
                exp_digits = true;
            }
            if (!exp_digits) return fail("invalid exponent");
        }
        if (!digits) return fail("expected number");
        const std::string token = text.substr(start, pos - start);
        char* end = nullptr;
        *value = std::strtod(token.c_str(), &end);
        if (!end || *end != '\0' || !std::isfinite(*value)) return fail("invalid number");
        return true;
    }

    bool parseValue(Json* out, int depth) {
        if (depth > 128) return fail("JSON nesting too deep");
        skip();
        if (pos >= text.size()) return fail("premature end");
        const char c = text[pos];
        if (c == '{') {
            ++pos;
            *out = Json::object();
            skip();
            if (consume('}')) return true;
            while (true) {
                std::string key;
                if (!parseString(&key)) return false;
                if (!consume(':')) return fail("expected ':'");
                Json value;
                if (!parseValue(&value, depth + 1)) return false;
                out->set(std::move(key), std::move(value));
                skip();
                if (consume('}')) return true;
                if (!consume(',')) return fail("expected ','");
            }
        }
        if (c == '[') {
            ++pos;
            *out = Json::array();
            skip();
            if (consume(']')) return true;
            while (true) {
                Json value;
                if (!parseValue(&value, depth + 1)) return false;
                out->push(std::move(value));
                skip();
                if (consume(']')) return true;
                if (!consume(',')) return fail("expected ','");
            }
        }
        if (c == '"') {
            std::string value;
            if (!parseString(&value)) return false;
            *out = Json(std::move(value));
            return true;
        }
        if (text.compare(pos, 4, "true") == 0) {
            pos += 4;
            *out = Json(true);
            return true;
        }
        if (text.compare(pos, 5, "false") == 0) {
            pos += 5;
            *out = Json(false);
            return true;
        }
        if (text.compare(pos, 4, "null") == 0) {
            pos += 4;
            *out = Json();
            return true;
        }
        double number = 0.0;
        if (!parseNumber(&number)) return false;
        *out = Json(number);
        return true;
    }
};

void escape_json(const std::string& text, std::string& out) {
    out.push_back('"');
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
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

}  // namespace

Json Json::parse(const std::string& text, std::string* error) {
    Parser parser(text);
    Json result;
    if (!parser.parseValue(&result, 0)) {
        if (error) *error = parser.error;
        return Json();
    }
    parser.skip();
    if (parser.pos != text.size()) {
        if (error) *error = "trailing bytes after JSON value at byte " + std::to_string(parser.pos);
        return Json();
    }
    if (error) error->clear();
    return result;
}

void Json::dumpTo(std::string& out, int indent, int depth) const {
    auto newline = [&](int d) {
        if (indent > 0) {
            out.push_back('\n');
            out.append(static_cast<std::size_t>(indent * d), ' ');
        }
    };
    switch (type_) {
        case Type::Null:
            out += "null";
            break;
        case Type::Bool:
            out += bool_ ? "true" : "false";
            break;
        case Type::Number: {
            if (!std::isfinite(number_)) {
                out += "null";
            } else {
                std::ostringstream stream;
                stream.imbue(std::locale::classic());
                stream << std::setprecision(15) << number_;
                out += stream.str();
            }
            break;
        }
        case Type::String:
            escape_json(string_, out);
            break;
        case Type::Array:
            out.push_back('[');
            for (std::size_t i = 0; i < array_.size(); ++i) {
                if (i) out.push_back(',');
                newline(depth + 1);
                array_[i].dumpTo(out, indent, depth + 1);
            }
            if (!array_.empty()) newline(depth);
            out.push_back(']');
            break;
        case Type::Object:
            out.push_back('{');
            for (std::size_t i = 0; i < object_.size(); ++i) {
                if (i) out.push_back(',');
                newline(depth + 1);
                escape_json(object_[i].first, out);
                out.push_back(':');
                if (indent > 0) out.push_back(' ');
                object_[i].second.dumpTo(out, indent, depth + 1);
            }
            if (!object_.empty()) newline(depth);
            out.push_back('}');
            break;
    }
}

std::string Json::dump(int indent) const {
    std::string out;
    dumpTo(out, indent, 0);
    return out;
}

}  // namespace soil
