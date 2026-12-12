#include "rsdiag/json.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace rsdiag {

JsonParseError::JsonParseError(const std::string& message, std::size_t line,
                               std::size_t column)
    : std::runtime_error(message), line_(line), column_(column) {}

std::int64_t Json::as_int64(std::int64_t fallback) const {
  if (!is_number() || !std::isfinite(number_)) return fallback;
  return static_cast<std::int64_t>(number_);
}

std::size_t Json::as_size(std::size_t fallback) const {
  if (!is_number() || !std::isfinite(number_) || number_ < 0.0) return fallback;
  return static_cast<std::size_t>(number_);
}

bool Json::contains(std::string_view key) const { return find(key) != nullptr; }

const Json* Json::find(std::string_view key) const {
  if (!is_object()) return nullptr;
  auto it = object_.find(std::string(key));
  return it == object_.end() ? nullptr : &it->second;
}

const Json* Json::find_any(const std::vector<std::string_view>& keys) const {
  for (const auto key : keys) {
    if (const Json* value = find(key)) return value;
  }
  return nullptr;
}

const Json& Json::at(std::string_view key) const {
  const Json* value = find(key);
  if (!value) throw std::out_of_range("missing JSON key: " + std::string(key));
  return *value;
}

JsonReader::JsonReader(std::istream& input, std::string source_name)
    : buffer_(input.rdbuf()), source_name_(std::move(source_name)) {}

int JsonReader::peek() {
  if (lookahead_ < 0) lookahead_ = buffer_->sgetc();
  return lookahead_;
}

char JsonReader::get() {
  int value = peek();
  if (value == EOF) fail("unexpected end of input");
  buffer_->sbumpc();
  lookahead_ = -1;
  if (value == '\n') {
    ++line_;
    column_ = 1;
  } else {
    ++column_;
  }
  return static_cast<char>(value);
}

void JsonReader::skip_whitespace() {
  while (true) {
    const int value = peek();
    if (value == ' ' || value == '\t' || value == '\r' || value == '\n') {
      get();
      continue;
    }
    break;
  }
}

char JsonReader::peek_nonspace() {
  skip_whitespace();
  const int value = peek();
  if (value == EOF) fail("unexpected end of input");
  return static_cast<char>(value);
}

bool JsonReader::at_end() {
  skip_whitespace();
  return peek() == EOF;
}

void JsonReader::expect(char expected) {
  if (peek_nonspace() != expected) {
    fail(std::string("expected '") + expected + "'");
  }
  get();
}

Json JsonReader::read_value() {
  skip_whitespace();
  switch (peek()) {
    case '{':
      return read_object();
    case '[':
      return read_array();
    case '"':
      return Json(read_string());
    case 't':
    case 'f':
    case 'n':
      return read_literal();
    case EOF:
      fail("unexpected end of input");
    default:
      return Json(read_number());
  }
}

Json JsonReader::read_object() {
  expect('{');
  Json::Object object;
  if (peek_nonspace() == '}') {
    get();
    return Json(std::move(object));
  }
  while (true) {
    skip_whitespace();
    if (peek() != '"') fail("object key must be a string");
    std::string key = read_string();
    expect(':');
    Json value = read_value();
    object.insert_or_assign(std::move(key), std::move(value));
    const char delimiter = peek_nonspace();
    if (delimiter == ',') {
      get();
      continue;
    }
    if (delimiter == '}') {
      get();
      return Json(std::move(object));
    }
    fail("expected ',' or '}' in object");
  }
}

Json JsonReader::read_array() {
  expect('[');
  Json::Array array;
  if (peek_nonspace() == ']') {
    get();
    return Json(std::move(array));
  }
  while (true) {
    array.push_back(read_value());
    const char delimiter = peek_nonspace();
    if (delimiter == ',') {
      get();
      continue;
    }
    if (delimiter == ']') {
      get();
      return Json(std::move(array));
    }
    fail("expected ',' or ']' in array");
  }
}

Json JsonReader::read_literal() {
  std::string literal;
  while (true) {
    const int value = peek();
    if ((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z')) {
      literal.push_back(get());
    } else {
      break;
    }
  }
  if (literal == "true") return Json(true);
  if (literal == "false") return Json(false);
  if (literal == "null") return Json(nullptr);
  fail("invalid JSON literal");
}

std::string JsonReader::read_string() {
  expect('"');
  std::string out;
  while (true) {
    const char value = get();
    if (value == '"') return out;
    if (static_cast<unsigned char>(value) < 0x20) {
      fail("unescaped control character in string");
    }
    if (value != '\\') {
      out.push_back(value);
      continue;
    }
    const char escape = get();
    switch (escape) {
      case '"':
        out.push_back('"');
        break;
      case '\\':
        out.push_back('\\');
        break;
      case '/':
        out.push_back('/');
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
      case 'u':
        out += read_unicode_escape();
        break;
      default:
        fail("invalid string escape");
    }
  }
}

std::string JsonReader::read_unicode_escape() {
  auto read_hex = [this]() -> std::uint32_t {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = get();
      value <<= 4;
      if (ch >= '0' && ch <= '9') {
        value += static_cast<std::uint32_t>(ch - '0');
      } else if (ch >= 'a' && ch <= 'f') {
        value += static_cast<std::uint32_t>(ch - 'a' + 10);
      } else if (ch >= 'A' && ch <= 'F') {
        value += static_cast<std::uint32_t>(ch - 'A' + 10);
      } else {
        fail("invalid unicode escape");
      }
    }
    return value;
  };

  std::uint32_t cp = read_hex();
  if (cp >= 0xD800 && cp <= 0xDBFF) {
    if (get() != '\\' || get() != 'u') fail("unpaired high surrogate");
    const std::uint32_t low = read_hex();
    if (low < 0xDC00 || low > 0xDFFF) fail("invalid low surrogate");
    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
  } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
    fail("unpaired low surrogate");
  }

  std::string out;
  append_utf8(out, cp);
  return out;
}

void JsonReader::append_utf8(std::string& out, std::uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

double JsonReader::read_number() {
  skip_whitespace();
  std::array<char, 128> token;
  std::size_t length = 0;
  const auto append = [&token, &length](const char ch) {
    if (length == token.size()) {
      throw std::runtime_error("JSON number exceeds 127 characters");
    }
    token[length++] = ch;
  };
  const int first = peek();
  if (first == EOF) fail("expected number");
  if (first == '-' || first == '+') append(get());

  bool digits = false;
  while (true) {
    const int value = peek();
    if (value >= '0' && value <= '9') {
      digits = true;
      append(get());
    } else {
      break;
    }
  }
  if (peek() == '.') {
    append(get());
    while (true) {
      const int value = peek();
      if (value >= '0' && value <= '9') {
        digits = true;
        append(get());
      } else {
        break;
      }
    }
  }
  if (peek() == 'e' || peek() == 'E') {
    append(get());
    if (peek() == '+' || peek() == '-') append(get());
    bool exponent_digits = false;
    while (true) {
      const int value = peek();
      if (value >= '0' && value <= '9') {
        exponent_digits = true;
        append(get());
      } else {
        break;
      }
    }
    if (!exponent_digits) fail("invalid exponent");
  }
  if (!digits) fail("invalid number");

  double value = 0.0;
  const char* begin = token.data();
  const char* end = token.data() + length;
  const auto result = std::from_chars(begin, end, value, std::chars_format::general);
  if (result.ec != std::errc() || result.ptr != end || !std::isfinite(value)) {
    fail("number is not finite or is out of range");
  }
  return value;
}

void JsonReader::read_number_array(std::vector<double>& out) {
  expect('[');
  if (peek_nonspace() == ']') {
    get();
    return;
  }
  while (true) {
    if (peek_nonspace() == '[' || peek_nonspace() == '{' ||
        peek_nonspace() == '"' || peek_nonspace() == 't' ||
        peek_nonspace() == 'f' || peek_nonspace() == 'n') {
      fail("accepted_values must be a numeric array");
    }
    out.push_back(read_number());
    const char delimiter = peek_nonspace();
    if (delimiter == ',') {
      get();
      continue;
    }
    if (delimiter == ']') {
      get();
      return;
    }
    fail("expected ',' or ']' in numeric array");
  }
}

[[noreturn]] void JsonReader::fail(const std::string& message) const {
  std::ostringstream out;
  if (!source_name_.empty()) out << source_name_ << ':';
  out << line_ << ':' << column_ << ": " << message;
  throw JsonParseError(out.str(), line_, column_);
}

std::string json_escape(std::string_view value) {
  std::string out;
  out.reserve(value.size() + 8);
  for (const unsigned char ch : value) {
    switch (ch) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (ch < 0x20) {
          constexpr char kHex[] = "0123456789abcdef";
          out += "\\u00";
          out.push_back(kHex[ch >> 4]);
          out.push_back(kHex[ch & 0x0F]);
        } else {
          out.push_back(static_cast<char>(ch));
        }
    }
  }
  return out;
}

std::string json_double(double value) {
  if (!std::isfinite(value)) return "null";
  char buffer[64];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                    std::chars_format::general,
                                    std::numeric_limits<double>::max_digits10);
  if (result.ec != std::errc()) return "null";
  return std::string(buffer, result.ptr);
}

}  // namespace rsdiag
