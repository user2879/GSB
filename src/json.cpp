#include "bridge/json.hpp"

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include "bridge/error.hpp"

namespace bridge {
namespace {

[[noreturn]] void type_error(const char* expected) {
  throw std::logic_error(std::string("JSON value is not ") + expected);
}

}  // namespace

bool JsonValue::as_bool() const {
  if (!is_bool()) {
    type_error("a boolean");
  }
  return bool_;
}

double JsonValue::as_number() const {
  if (!is_number()) {
    type_error("a number");
  }
  return number_;
}

const std::string& JsonValue::as_string() const {
  if (!is_string()) {
    type_error("a string");
  }
  return string_;
}

const std::vector<JsonValue>& JsonValue::as_array() const {
  if (!is_array()) {
    type_error("an array");
  }
  return array_;
}

const std::map<std::string, JsonValue>& JsonValue::as_object() const {
  if (!is_object()) {
    type_error("an object");
  }
  return object_;
}

const JsonValue* JsonValue::find(std::string_view key) const noexcept {
  if (!is_object()) {
    return nullptr;
  }
  const auto it = object_.find(std::string(key));
  return it == object_.end() ? nullptr : &it->second;
}

const JsonValue* JsonValue::find_any(
    std::initializer_list<std::string_view> keys) const noexcept {
  for (const std::string_view key : keys) {
    if (const JsonValue* value = find(key)) {
      return value;
    }
  }
  return nullptr;
}

class JsonParser {
 public:
  JsonParser(std::string_view text, std::string_view source)
      : text_(text), source_(source) {}

  JsonValue parse() {
    skip_space();
    JsonValue value = parse_value();
    skip_space();
    if (pos_ != text_.size()) {
      fail("unexpected trailing data");
    }
    return value;
  }

 private:
  [[noreturn]] void fail(const std::string& message) const {
    std::ostringstream out;
    out << "JSON parse error";
    if (!source_.empty()) {
      out << " in " << source_;
    }
    out << " at byte " << pos_ << ": " << message;
    throw AppError(ErrorCode::Parse, out.str());
  }

  void skip_space() {
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
        ++pos_;
      } else if (c == '/' && pos_ + 1 < text_.size() && text_[pos_ + 1] == '/') {
        pos_ += 2;
        while (pos_ < text_.size() && text_[pos_] != '\n') {
          ++pos_;
        }
      } else if (c == '/' && pos_ + 1 < text_.size() && text_[pos_ + 1] == '*') {
        pos_ += 2;
        while (pos_ + 1 < text_.size() &&
               !(text_[pos_] == '*' && text_[pos_ + 1] == '/')) {
          ++pos_;
        }
        if (pos_ + 1 >= text_.size()) {
          fail("unterminated block comment");
        }
        pos_ += 2;
      } else {
        break;
      }
    }
  }

  char peek() const {
    if (pos_ >= text_.size()) {
      fail("unexpected end of input");
    }
    return text_[pos_];
  }

  void expect(char c) {
    if (peek() != c) {
      fail(std::string("expected '") + c + "'");
    }
    ++pos_;
  }

  JsonValue parse_value() {
    skip_space();
    const char c = peek();
    if (c == '{') {
      return parse_object();
    }
    if (c == '[') {
      return parse_array();
    }
    if (c == '"') {
      JsonValue value;
      value.type_ = JsonValue::Type::String;
      value.string_ = parse_string();
      return value;
    }
    if (c == 't') {
      consume_literal("true");
      JsonValue value;
      value.type_ = JsonValue::Type::Bool;
      value.bool_ = true;
      return value;
    }
    if (c == 'f') {
      consume_literal("false");
      JsonValue value;
      value.type_ = JsonValue::Type::Bool;
      value.bool_ = false;
      return value;
    }
    if (c == 'n') {
      consume_literal("null");
      return JsonValue{};
    }
    return parse_number();
  }

  JsonValue parse_object() {
    expect('{');
    JsonValue value;
    value.type_ = JsonValue::Type::Object;
    skip_space();
    if (peek() == '}') {
      ++pos_;
      return value;
    }
    while (true) {
      skip_space();
      if (peek() != '"') {
        fail("object key must be a string");
      }
      std::string key = parse_string();
      skip_space();
      expect(':');
      JsonValue child = parse_value();
      value.object_[std::move(key)] = std::move(child);
      skip_space();
      const char c = peek();
      if (c == ',') {
        ++pos_;
        continue;
      }
      if (c == '}') {
        ++pos_;
        return value;
      }
      fail("expected ',' or '}' in object");
    }
  }

  JsonValue parse_array() {
    expect('[');
    JsonValue value;
    value.type_ = JsonValue::Type::Array;
    skip_space();
    if (peek() == ']') {
      ++pos_;
      return value;
    }
    while (true) {
      value.array_.push_back(parse_value());
      skip_space();
      const char c = peek();
      if (c == ',') {
        ++pos_;
        continue;
      }
      if (c == ']') {
        ++pos_;
        return value;
      }
      fail("expected ',' or ']' in array");
    }
  }

  std::string parse_string() {
    expect('"');
    std::string out;
    while (pos_ < text_.size()) {
      const char c = text_[pos_++];
      if (c == '"') {
        return out;
      }
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (pos_ >= text_.size()) {
        fail("unterminated escape sequence");
      }
      const char esc = text_[pos_++];
      switch (esc) {
        case '"':
        case '\\':
        case '/':
          out.push_back(esc);
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          if (pos_ + 4 > text_.size()) {
            fail("short unicode escape");
          }
          unsigned code = 0;
          for (int i = 0; i < 4; ++i) {
            const char h = text_[pos_++];
            code <<= 4U;
            if (h >= '0' && h <= '9') {
              code += static_cast<unsigned>(h - '0');
            } else if (h >= 'a' && h <= 'f') {
              code += static_cast<unsigned>(h - 'a' + 10);
            } else if (h >= 'A' && h <= 'F') {
              code += static_cast<unsigned>(h - 'A' + 10);
            } else {
              fail("invalid unicode escape");
            }
          }
          if (code <= 0x7FU) {
            out.push_back(static_cast<char>(code));
          } else if (code <= 0x7FFU) {
            out.push_back(static_cast<char>(0xC0U | (code >> 6U)));
            out.push_back(static_cast<char>(0x80U | (code & 0x3FU)));
          } else {
            out.push_back(static_cast<char>(0xE0U | (code >> 12U)));
            out.push_back(static_cast<char>(0x80U | ((code >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (code & 0x3FU)));
          }
          break;
        }
        default:
          fail("unknown escape sequence");
      }
    }
    fail("unterminated string");
  }

  JsonValue parse_number() {
    const std::size_t begin = pos_;
    if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) {
      ++pos_;
    }
    bool digits = false;
    while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
      digits = true;
      ++pos_;
    }
    if (pos_ < text_.size() && text_[pos_] == '.') {
      ++pos_;
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        digits = true;
        ++pos_;
      }
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) {
        ++pos_;
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
    }
    if (!digits) {
      fail("invalid number");
    }
    double number = 0.0;
    const char* first = text_.data() + begin;
    const char* last = text_.data() + pos_;
    const auto result = std::from_chars(first, last, number);
    if (result.ec != std::errc{} || result.ptr != last) {
      char* end = nullptr;
      errno = 0;
      number = std::strtod(std::string(first, last).c_str(), &end);
      if (errno != 0 || end == nullptr) {
        fail("invalid number");
      }
    }
    JsonValue value;
    value.type_ = JsonValue::Type::Number;
    value.number_ = number;
    return value;
  }

  void consume_literal(std::string_view literal) {
    if (text_.substr(pos_, literal.size()) != literal) {
      fail("invalid literal");
    }
    pos_ += literal.size();
  }

  std::string_view text_;
  std::string_view source_;
  std::size_t pos_ = 0;
};

JsonValue JsonValue::parse(std::string_view text, std::string_view source) {
  return JsonParser(text, source).parse();
}

JsonValue JsonValue::parse_file(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw AppError(ErrorCode::Io, "cannot open JSON file: " + path);
  }
  std::ostringstream buffer;
  buffer << input.rdbuf();
  if (!input.good() && !input.eof()) {
    throw AppError(ErrorCode::Io, "cannot read JSON file: " + path);
  }
  const std::string text = buffer.str();
  return parse(text, path);
}

}  // namespace bridge
