#include "foldrecode/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>

namespace foldrecode {

namespace {

class Parser {
 public:
  explicit Parser(const std::string& s) : s_(s) {}

  bool parse(JsonValue* out) {
    skip_ws();
    if (!value(out)) return false;
    skip_ws();
    if (pos_ != s_.size()) {
      fail("trailing characters");
      return false;
    }
    return true;
  }

  const std::string& error() const { return error_; }
  size_t position() const { return pos_; }

 private:
  void fail(const std::string& what) {
    if (error_.empty()) {
      error_ = what + " at byte " + std::to_string(pos_);
    }
  }
  void skip_ws() {
    while (pos_ < s_.size()) {
      char c = s_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }
  bool consume(char c) {
    if (pos_ < s_.size() && s_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }
  bool literal(const char* text) {
    size_t n = std::char_traits<char>::length(text);
    if (s_.compare(pos_, n, text) == 0) {
      pos_ += n;
      return true;
    }
    return false;
  }

  bool value(JsonValue* out) {
    if (pos_ >= s_.size()) return fail("unexpected end of input"), false;
    char c = s_[pos_];
    switch (c) {
      case 'n':
        if (!literal("null")) return fail("invalid literal"), false;
        *out = JsonValue(nullptr);
        return true;
      case 't':
        if (!literal("true")) return fail("invalid literal"), false;
        *out = JsonValue(true);
        return true;
      case 'f':
        if (!literal("false")) return fail("invalid literal"), false;
        *out = JsonValue(false);
        return true;
      case '"': {
        std::string s;
        if (!string(&s)) return false;
        *out = JsonValue(std::move(s));
        return true;
      }
      case '[': return array(out);
      case '{': return object(out);
      default:
        if ((c >= '0' && c <= '9') || c == '-') return number(out);
        return fail("unexpected character"), false;
    }
  }

  bool array(JsonValue* out) {
    consume('[');
    JsonValue::Array arr;
    skip_ws();
    if (consume(']')) {
      *out = JsonValue(std::move(arr));
      return true;
    }
    for (;;) {
      JsonValue v;
      skip_ws();
      if (!value(&v)) return false;
      arr.push_back(std::move(v));
      skip_ws();
      if (consume(']')) break;
      if (!consume(',')) return fail("expected ',' or ']'"), false;
      skip_ws();
    }
    *out = JsonValue(std::move(arr));
    return true;
  }

  bool object(JsonValue* out) {
    consume('{');
    JsonValue::Object obj;
    skip_ws();
    if (consume('}')) {
      *out = JsonValue(std::move(obj));
      return true;
    }
    for (;;) {
      skip_ws();
      std::string key;
      if (!string(&key)) return false;
      skip_ws();
      if (!consume(':')) return fail("expected ':'"), false;
      JsonValue v;
      skip_ws();
      if (!value(&v)) return false;
      obj.emplace(std::move(key), std::move(v));
      skip_ws();
      if (consume('}')) break;
      if (!consume(',')) return fail("expected ',' or '}'"), false;
    }
    *out = JsonValue(std::move(obj));
    return true;
  }

  bool string(std::string* out) {
    if (!consume('"')) return fail("expected string"), false;
    out->clear();
    while (pos_ < s_.size()) {
      unsigned char c = static_cast<unsigned char>(s_[pos_++]);
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= s_.size()) return fail("unterminated escape"), false;
        char e = s_[pos_++];
        switch (e) {
          case '"': out->push_back('"'); break;
          case '\\': out->push_back('\\'); break;
          case '/': out->push_back('/'); break;
          case 'b': out->push_back('\b'); break;
          case 'f': out->push_back('\f'); break;
          case 'n': out->push_back('\n'); break;
          case 'r': out->push_back('\r'); break;
          case 't': out->push_back('\t'); break;
          case 'u': {
            if (pos_ + 4 > s_.size()) return fail("short unicode escape"), false;
            unsigned code = 0;
            for (int i = 0; i < 4; ++i) {
              char h = s_[pos_++];
              code <<= 4;
              if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
              else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
              else return fail("invalid unicode escape"), false;
            }
            if (code < 0x80) {
              out->push_back(static_cast<char>(code));
            } else if (code < 0x800) {
              out->push_back(static_cast<char>(0xC0 | (code >> 6)));
              out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
            } else {
              out->push_back(static_cast<char>(0xE0 | (code >> 12)));
              out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
              out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
            }
            break;
          }
          default: return fail("invalid escape"), false;
        }
      } else if (c < 0x20) {
        return fail("control character in string"), false;
      } else {
        out->push_back(static_cast<char>(c));
      }
    }
    return fail("unterminated string"), false;
  }

  bool number(JsonValue* out) {
    size_t start = pos_;
    if (consume('-')) {}
    if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
      return fail("invalid number"), false;
    }
    if (s_[pos_] == '0') {
      ++pos_;
    } else {
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
    }
    bool is_float = false;
    if (pos_ < s_.size() && s_[pos_] == '.') {
      is_float = true;
      ++pos_;
      if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
        return fail("invalid fraction"), false;
      }
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      is_float = true;
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
        return fail("invalid exponent"), false;
      }
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
    }
    std::string token = s_.substr(start, pos_ - start);
    if (!is_float) {
      errno = 0;
      char* end = nullptr;
      long long v = std::strtoll(token.c_str(), &end, 10);
      if (errno == 0 && end && *end == '\0') {
        *out = JsonValue(v);
        return true;
      }
    }
    errno = 0;
    char* end = nullptr;
    double d = std::strtod(token.c_str(), &end);
    if (errno != 0 || !end || *end != '\0' || !std::isfinite(d)) {
      return fail("invalid number"), false;
    }
    *out = JsonValue(d);
    return true;
  }

  const std::string& s_;
  size_t pos_ = 0;
  std::string error_;
};

void dump_impl(const JsonValue& v, std::string* out, int indent, int depth) {
  auto newline = [&](int d) {
    if (indent >= 0) {
      out->push_back('\n');
      out->append(static_cast<size_t>(indent * d), ' ');
    }
  };
  if (v.is_null()) {
    out->append("null");
  } else if (v.is_bool()) {
    out->append(v.as_bool() ? "true" : "false");
  } else if (v.is_int()) {
    out->append(std::to_string(v.as_int()));
  } else if (v.is_double()) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.17g", v.as_double());
    out->append(buf);
  } else if (v.is_string()) {
    out->push_back('"');
    out->append(json_escape(v.as_string()));
    out->push_back('"');
  } else if (v.is_array()) {
    const auto& a = v.as_array();
    out->push_back('[');
    for (size_t i = 0; i < a.size(); ++i) {
      if (i) out->push_back(',');
      if (indent >= 0) newline(depth + 1);
      dump_impl(a[i], out, indent, depth + 1);
    }
    if (!a.empty() && indent >= 0) newline(depth);
    out->push_back(']');
  } else if (v.is_object()) {
    const auto& o = v.as_object();
    out->push_back('{');
    size_t i = 0;
    for (const auto& kv : o) {
      if (i++) out->push_back(',');
      if (indent >= 0) newline(depth + 1);
      out->push_back('"');
      out->append(json_escape(kv.first));
      out->append("\":");
      if (indent >= 0) out->push_back(' ');
      dump_impl(kv.second, out, indent, depth + 1);
    }
    if (!o.empty() && indent >= 0) newline(depth);
    out->push_back('}');
  }
}

}  // namespace

bool JsonValue::parse(const std::string& text, JsonValue* out, std::string* error) {
  Parser p(text);
  if (!p.parse(out)) {
    if (error) *error = p.error();
    return false;
  }
  return true;
}

std::string JsonValue::dump(int indent) const {
  std::string out;
  dump_impl(*this, &out, indent, 0);
  return out;
}

std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  static const char* hex = "0123456789abcdef";
  for (unsigned char c : s) {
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
          out.push_back(hex[c >> 4]);
          out.push_back(hex[c & 15]);
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  return out;
}

}  // namespace foldrecode
