#include "diffraction/json.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <system_error>

namespace diffraction {

namespace {

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  bool parse(Json& out) {
    skipSpace();
    if (!parseValue(out, 0)) return false;
    skipSpace();
    if (pos_ != text_.size()) {
      fail("unexpected trailing characters");
      return false;
    }
    return true;
  }

  const std::string& error() const { return error_; }

 private:
  void skipSpace() {
    while (pos_ < text_.size()) {
      const char ch = text_[pos_];
      if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool fail(const std::string& message) {
    if (error_.empty()) {
      error_ = message + " at byte " + std::to_string(pos_);
    }
    return false;
  }

  bool parseValue(Json& out, int depth) {
    if (depth > 128) return fail("JSON nesting is too deep");
    skipSpace();
    if (pos_ >= text_.size()) return fail("unexpected end of JSON");
    const char ch = text_[pos_];
    if (ch == '{') return parseObject(out, depth + 1);
    if (ch == '[') return parseArray(out, depth + 1);
    if (ch == '"') {
      out.type = Json::Type::String;
      return parseString(out.string);
    }
    if (ch == 't' || ch == 'f') return parseBool(out);
    if (ch == 'n') return parseNull(out);
    if (ch == 'N' || ch == 'I' ||
        (ch == '-' && text_.substr(pos_, 9) == "-Infinity")) {
      return parseNonFinite(out);
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) return parseNumber(out);
    return fail("unexpected character while parsing value");
  }

  bool parseObject(Json& out, int depth) {
    out.type = Json::Type::Object;
    out.object.clear();
    ++pos_;  // '{'
    skipSpace();
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return true;
    }
    for (;;) {
      skipSpace();
      if (pos_ >= text_.size() || text_[pos_] != '"') {
        return fail("object key must be a string");
      }
      std::string key;
      if (!parseString(key)) return false;
      skipSpace();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return fail("expected ':' after object key");
      }
      ++pos_;
      Json value;
      if (!parseValue(value, depth)) return false;
      out.object.emplace_back(std::move(key), std::move(value));
      skipSpace();
      if (pos_ >= text_.size()) return fail("unterminated object");
      if (text_[pos_] == '}') {
        ++pos_;
        return true;
      }
      if (text_[pos_] != ',') return fail("expected ',' or '}' in object");
      ++pos_;
    }
  }

  bool parseArray(Json& out, int depth) {
    out.type = Json::Type::Array;
    out.array.clear();
    ++pos_;  // '['
    skipSpace();
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      return true;
    }
    for (;;) {
      Json value;
      if (!parseValue(value, depth)) return false;
      out.array.emplace_back(std::move(value));
      skipSpace();
      if (pos_ >= text_.size()) return fail("unterminated array");
      if (text_[pos_] == ']') {
        ++pos_;
        return true;
      }
      if (text_[pos_] != ',') return fail("expected ',' or ']' in array");
      ++pos_;
    }
  }

  static void appendUtf8(std::string& out, std::uint32_t codepoint) {
    if (codepoint <= 0x7f) {
      out.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7ff) {
      out.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
      out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else if (codepoint <= 0xffff) {
      out.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
      out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else {
      out.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
      out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    }
  }

  bool parseHex4(std::uint32_t& value) {
    if (pos_ + 4 > text_.size()) return fail("truncated \\u escape");
    value = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = text_[pos_++];
      value <<= 4;
      if (ch >= '0' && ch <= '9') value |= static_cast<std::uint32_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f') value |= static_cast<std::uint32_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F') value |= static_cast<std::uint32_t>(ch - 'A' + 10);
      else return fail("invalid \\u escape");
    }
    return true;
  }

  bool parseString(std::string& out) {
    out.clear();
    if (pos_ >= text_.size() || text_[pos_] != '"') return fail("expected string");
    ++pos_;
    while (pos_ < text_.size()) {
      const unsigned char ch = static_cast<unsigned char>(text_[pos_++]);
      if (ch == '"') return true;
      if (ch == '\\') {
        if (pos_ >= text_.size()) return fail("truncated string escape");
        const char esc = text_[pos_++];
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
            std::uint32_t first = 0;
            if (!parseHex4(first)) return false;
            std::uint32_t codepoint = first;
            if (first >= 0xd800 && first <= 0xdbff) {
              if (pos_ + 2 > text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
                return fail("unpaired high surrogate");
              }
              pos_ += 2;
              std::uint32_t second = 0;
              if (!parseHex4(second)) return false;
              if (second < 0xdc00 || second > 0xdfff) {
                return fail("invalid low surrogate");
              }
              codepoint = 0x10000 + ((first - 0xd800) << 10) + (second - 0xdc00);
            } else if (first >= 0xdc00 && first <= 0xdfff) {
              return fail("unpaired low surrogate");
            }
            appendUtf8(out, codepoint);
            break;
          }
          default: return fail("invalid string escape");
        }
      } else if (ch < 0x20) {
        return fail("control character in string");
      } else {
        out.push_back(static_cast<char>(ch));
      }
    }
    return fail("unterminated string");
  }

  bool parseBool(Json& out) {
    if (text_.substr(pos_, 4) == "true") {
      pos_ += 4;
      out.type = Json::Type::Bool;
      out.boolean = true;
      return true;
    }
    if (text_.substr(pos_, 5) == "false") {
      pos_ += 5;
      out.type = Json::Type::Bool;
      out.boolean = false;
      return true;
    }
    return fail("invalid boolean literal");
  }

  bool parseNull(Json& out) {
    if (text_.substr(pos_, 4) != "null") return fail("invalid null literal");
    pos_ += 4;
    out.type = Json::Type::Null;
    return true;
  }

  bool parseNonFinite(Json& out) {
    if (text_.substr(pos_, 3) == "NaN") {
      pos_ += 3;
      out.type = Json::Type::Number;
      out.number = std::numeric_limits<double>::quiet_NaN();
      return true;
    }
    if (text_.substr(pos_, 8) == "Infinity") {
      pos_ += 8;
      out.type = Json::Type::Number;
      out.number = std::numeric_limits<double>::infinity();
      return true;
    }
    if (text_.substr(pos_, 9) == "-Infinity") {
      pos_ += 9;
      out.type = Json::Type::Number;
      out.number = -std::numeric_limits<double>::infinity();
      return true;
    }
    return fail("invalid non-finite number literal");
  }

  bool parseNumber(Json& out) {
    const std::size_t begin = pos_;
    bool negative = false;
    if (text_[pos_] == '-') {
      negative = true;
      ++pos_;
    }
    if (pos_ >= text_.size()) return fail("truncated number");
    if (text_[pos_] == '0') {
      ++pos_;
    } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
    } else {
      return fail("invalid number");
    }
    if (pos_ < text_.size() && text_[pos_] == '.') {
      ++pos_;
      if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
        return fail("invalid fraction");
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
      if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
        return fail("invalid exponent");
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
    }

    double value = 0.0;
    const char* first = text_.data() + begin;
    const char* last = text_.data() + pos_;
    const auto result = std::from_chars(first, last, value, std::chars_format::general);
    if (result.ec == std::errc::result_out_of_range) {
      value = negative ? -std::numeric_limits<double>::infinity()
                       : std::numeric_limits<double>::infinity();
    } else if (result.ec != std::errc() || result.ptr != last) {
      return fail("invalid number");
    }
    out.type = Json::Type::Number;
    out.number = value;
    return true;
  }

  std::string_view text_;
  std::size_t pos_ = 0;
  std::string error_;
};

}  // namespace

const Json* Json::find(std::string_view key) const {
  for (const auto& item : object) {
    if (item.first == key) return &item.second;
  }
  return nullptr;
}

Json* Json::find(std::string_view key) {
  for (auto& item : object) {
    if (item.first == key) return &item.second;
  }
  return nullptr;
}

bool parseJson(std::string_view text, Json& out, std::string& error) {
  Parser parser(text);
  out = Json{};
  if (!parser.parse(out)) {
    error = parser.error();
    return false;
  }
  return true;
}

}  // namespace diffraction
