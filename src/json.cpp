#include "gsb/json.hpp"

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <sstream>

namespace gsb {
namespace {

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  bool parse(JsonValue& value, std::string& error) {
    skipWhitespace();
    if (!parseValue(value, error)) {
      return false;
    }
    skipWhitespace();
    if (position_ != text_.size()) {
      return fail(error, "trailing characters after JSON value");
    }
    return true;
  }

 private:
  bool fail(std::string& error, const std::string& message) {
    error = message + " at byte " + std::to_string(position_);
    return false;
  }

  void skipWhitespace() {
    while (position_ < text_.size()) {
      const char c = text_[position_];
      if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
        break;
      }
      ++position_;
    }
  }

  bool consume(char expected) {
    if (position_ >= text_.size() || text_[position_] != expected) {
      return false;
    }
    ++position_;
    return true;
  }

  bool parseValue(JsonValue& value, std::string& error) {
    if (position_ >= text_.size()) {
      return fail(error, "unexpected end of JSON");
    }
    switch (text_[position_]) {
      case 'n':
        return parseLiteral("null", JsonValue::Kind::Null, value, error);
      case 't':
        value.kind = JsonValue::Kind::Bool;
        value.boolean = true;
        return parseLiteral("true", JsonValue::Kind::Bool, value, error);
      case 'f':
        value.kind = JsonValue::Kind::Bool;
        value.boolean = false;
        return parseLiteral("false", JsonValue::Kind::Bool, value, error);
      case '"':
        value.kind = JsonValue::Kind::String;
        return parseString(value.string_value, error);
      case '[':
        return parseArray(value, error);
      case '{':
        return parseObject(value, error);
      default:
        if (text_[position_] == '-' || (text_[position_] >= '0' && text_[position_] <= '9')) {
          return parseNumber(value, error);
        }
        return fail(error, "unexpected JSON token");
    }
  }

  bool parseLiteral(std::string_view literal, JsonValue::Kind kind,
                    JsonValue& value, std::string& error) {
    if (text_.substr(position_, literal.size()) != literal) {
      return fail(error, "invalid JSON literal");
    }
    position_ += literal.size();
    value.kind = kind;
    return true;
  }

  bool parseString(std::string& output, std::string& error) {
    if (!consume('"')) {
      return fail(error, "expected string");
    }
    output.clear();
    while (position_ < text_.size()) {
      const unsigned char c = static_cast<unsigned char>(text_[position_++]);
      if (c == '"') {
        return true;
      }
      if (c == '\\') {
        if (position_ >= text_.size()) {
          return fail(error, "truncated string escape");
        }
        const char escape = text_[position_++];
        switch (escape) {
          case '"': output.push_back('"'); break;
          case '\\': output.push_back('\\'); break;
          case '/': output.push_back('/'); break;
          case 'b': output.push_back('\b'); break;
          case 'f': output.push_back('\f'); break;
          case 'n': output.push_back('\n'); break;
          case 'r': output.push_back('\r'); break;
          case 't': output.push_back('\t'); break;
          case 'u': {
            uint32_t codepoint = 0;
            if (!readHex4(codepoint)) {
              return fail(error, "invalid \\u escape");
            }
            if (codepoint >= 0xD800 && codepoint <= 0xDBFF) {
              if (position_ + 2 > text_.size() || text_[position_] != '\\' ||
                  text_[position_ + 1] != 'u') {
                return fail(error, "unpaired high surrogate");
              }
              position_ += 2;
              uint32_t low = 0;
              if (!readHex4(low) || low < 0xDC00 || low > 0xDFFF) {
                return fail(error, "invalid low surrogate");
              }
              codepoint = 0x10000u + ((codepoint - 0xD800u) << 10u) +
                          (low - 0xDC00u);
            } else if (codepoint >= 0xDC00 && codepoint <= 0xDFFF) {
              return fail(error, "unpaired low surrogate");
            }
            appendUtf8(codepoint, output);
            break;
          }
          default:
            return fail(error, "invalid string escape");
        }
      } else if (c < 0x20) {
        return fail(error, "unescaped control character in string");
      } else {
        output.push_back(static_cast<char>(c));
      }
    }
    return fail(error, "unterminated string");
  }

  bool readHex4(uint32_t& value) {
    if (position_ + 4 > text_.size()) {
      return false;
    }
    value = 0;
    for (unsigned i = 0; i < 4; ++i) {
      const char c = text_[position_++];
      uint32_t digit = 0;
      if (c >= '0' && c <= '9') {
        digit = static_cast<uint32_t>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        digit = static_cast<uint32_t>(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
        digit = static_cast<uint32_t>(c - 'A' + 10);
      } else {
        return false;
      }
      value = (value << 4u) | digit;
    }
    return true;
  }

  static void appendUtf8(uint32_t cp, std::string& output) {
    if (cp <= 0x7Fu) {
      output.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
      output.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
      output.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
      output.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
      output.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
      output.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
      output.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
      output.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
      output.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
      output.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
  }

  bool parseNumber(JsonValue& value, std::string& error) {
    const size_t start = position_;
    if (text_[position_] == '-') {
      ++position_;
    }
    if (position_ >= text_.size()) {
      return fail(error, "truncated number");
    }
    if (text_[position_] == '0') {
      ++position_;
    } else if (text_[position_] >= '1' && text_[position_] <= '9') {
      while (position_ < text_.size() && text_[position_] >= '0' &&
             text_[position_] <= '9') {
        ++position_;
      }
    } else {
      return fail(error, "invalid number");
    }
    if (position_ < text_.size() && text_[position_] == '.') {
      ++position_;
      if (position_ >= text_.size() || text_[position_] < '0' || text_[position_] > '9') {
        return fail(error, "invalid fraction");
      }
      while (position_ < text_.size() && text_[position_] >= '0' &&
             text_[position_] <= '9') {
        ++position_;
      }
    }
    if (position_ < text_.size() &&
        (text_[position_] == 'e' || text_[position_] == 'E')) {
      ++position_;
      if (position_ < text_.size() &&
          (text_[position_] == '+' || text_[position_] == '-')) {
        ++position_;
      }
      if (position_ >= text_.size() || text_[position_] < '0' || text_[position_] > '9') {
        return fail(error, "invalid exponent");
      }
      while (position_ < text_.size() && text_[position_] >= '0' &&
             text_[position_] <= '9') {
        ++position_;
      }
    }
    value.kind = JsonValue::Kind::Number;
    value.number_text.assign(text_.substr(start, position_ - start));
    return true;
  }

  bool parseArray(JsonValue& value, std::string& error) {
    if (!consume('[')) {
      return fail(error, "expected array");
    }
    value.kind = JsonValue::Kind::Array;
    value.array.clear();
    skipWhitespace();
    if (consume(']')) {
      return true;
    }
    for (;;) {
      JsonValue item;
      skipWhitespace();
      if (!parseValue(item, error)) {
        return false;
      }
      value.array.push_back(std::move(item));
      skipWhitespace();
      if (consume(']')) {
        return true;
      }
      if (!consume(',')) {
        return fail(error, "expected comma in array");
      }
    }
  }

  bool parseObject(JsonValue& value, std::string& error) {
    if (!consume('{')) {
      return fail(error, "expected object");
    }
    value.kind = JsonValue::Kind::Object;
    value.object.clear();
    skipWhitespace();
    if (consume('}')) {
      return true;
    }
    for (;;) {
      skipWhitespace();
      std::string key;
      if (!parseString(key, error)) {
        return false;
      }
      skipWhitespace();
      if (!consume(':')) {
        return fail(error, "expected colon after object key");
      }
      skipWhitespace();
      JsonValue item;
      if (!parseValue(item, error)) {
        return false;
      }
      value.object[key] = std::move(item);
      skipWhitespace();
      if (consume('}')) {
        return true;
      }
      if (!consume(',')) {
        return fail(error, "expected comma in object");
      }
    }
  }

  std::string_view text_;
  size_t position_ = 0;
};

}

const JsonValue* JsonValue::find(std::string_view key) const {
  if (kind != Kind::Object) {
    return nullptr;
  }
  const auto it = object.find(std::string(key));
  return it == object.end() ? nullptr : &it->second;
}

bool JsonValue::asUint64(uint64_t& value) const {
  if (kind == Kind::Number) {
    if (number_text.empty() || number_text[0] == '-' ||
        number_text.find_first_of(".eE") != std::string::npos) {
      return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(number_text.c_str(), &end, 10);
    if (errno != 0 || end == nullptr || *end != '\0') {
      return false;
    }
    value = static_cast<uint64_t>(parsed);
    return true;
  }
  if (kind == Kind::String) {
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(string_value.c_str(), &end, 10);
    if (errno != 0 || end == nullptr || *end != '\0' || string_value.empty()) {
      return false;
    }
    value = static_cast<uint64_t>(parsed);
    return true;
  }
  return false;
}

bool JsonValue::asInt64(int64_t& value) const {
  if (kind != Kind::Number || number_text.empty() ||
      number_text.find_first_of(".eE") != std::string::npos) {
    return false;
  }
  errno = 0;
  char* end = nullptr;
  const long long parsed = std::strtoll(number_text.c_str(), &end, 10);
  if (errno != 0 || end == nullptr || *end != '\0') {
    return false;
  }
  value = static_cast<int64_t>(parsed);
  return true;
}

bool JsonValue::asDouble(double& value) const {
  if (kind != Kind::Number) {
    return false;
  }
  errno = 0;
  char* end = nullptr;
  const double parsed = std::strtod(number_text.c_str(), &end);
  if (errno != 0 || end == nullptr || *end != '\0' || !std::isfinite(parsed)) {
    return false;
  }
  value = parsed;
  return true;
}

bool parseJson(std::string_view text, JsonValue& value, std::string& error) {
  Parser parser(text);
  return parser.parse(value, error);
}

std::string jsonEscape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8);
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
          static const char hex[] = "0123456789abcdef";
          out += "\\u00";
          out.push_back(hex[(c >> 4u) & 0xFu]);
          out.push_back(hex[c & 0xFu]);
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  return out;
}

std::string formatDouble(double value) {
  std::ostringstream stream;
  stream << std::setprecision(12) << value;
  return stream.str();
}

}
