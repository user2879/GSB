#pragma once

#include <cstdint>
#include <istream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace rsdiag {

class Json {
 public:
  using Array = std::vector<Json>;
  using Object = std::map<std::string, Json>;

  enum class Type { Null, Bool, Number, String, Array, Object };

  Json() = default;
  Json(std::nullptr_t) : type_(Type::Null) {}
  Json(bool value) : type_(Type::Bool), bool_(value) {}
  Json(double value) : type_(Type::Number), number_(value) {}
  Json(std::int64_t value) : type_(Type::Number), number_(static_cast<double>(value)) {}
  Json(int value) : Json(static_cast<std::int64_t>(value)) {}
  Json(std::size_t value) : Json(static_cast<std::int64_t>(value)) {}
  Json(std::string value) : type_(Type::String), string_(std::move(value)) {}
  Json(const char* value) : Json(std::string(value)) {}
  Json(Array value) : type_(Type::Array), array_(std::move(value)) {}
  Json(Object value) : type_(Type::Object), object_(std::move(value)) {}

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::Null; }
  bool is_bool() const { return type_ == Type::Bool; }
  bool is_number() const { return type_ == Type::Number; }
  bool is_string() const { return type_ == Type::String; }
  bool is_array() const { return type_ == Type::Array; }
  bool is_object() const { return type_ == Type::Object; }

  bool as_bool(bool fallback = false) const { return is_bool() ? bool_ : fallback; }
  double as_double(double fallback = 0.0) const { return is_number() ? number_ : fallback; }
  std::int64_t as_int64(std::int64_t fallback = 0) const;
  std::size_t as_size(std::size_t fallback = 0) const;
  const std::string& as_string() const { return string_; }
  std::string as_string_or(std::string fallback = {}) const {
    return is_string() ? string_ : std::move(fallback);
  }

  const Array& array() const { return array_; }
  Array& array() { return array_; }
  const Object& object() const { return object_; }
  Object& object() { return object_; }

  bool contains(std::string_view key) const;
  const Json* find(std::string_view key) const;
  const Json* find_any(const std::vector<std::string_view>& keys) const;
  const Json& at(std::string_view key) const;

 private:
  Type type_ = Type::Null;
  bool bool_ = false;
  double number_ = 0.0;
  std::string string_;
  Array array_;
  Object object_;
};

class JsonParseError : public std::runtime_error {
 public:
  JsonParseError(const std::string& message, std::size_t line, std::size_t column);
  std::size_t line() const { return line_; }
  std::size_t column() const { return column_; }

 private:
  std::size_t line_;
  std::size_t column_;
};

// A character-stream JSON reader. It intentionally does not require the whole
// input file to be resident in memory; callers can consume one top-level JSON
// value at a time. This is what keeps the 900 x 200000 worst case bounded.
class JsonReader {
 public:
  explicit JsonReader(std::istream& input, std::string source_name = {});

  Json read_value();
  bool at_end();
  char peek_nonspace();
  char get();
  void expect(char expected);
  std::string read_string();
  double read_number();
  void read_number_array(std::vector<double>& out);

  std::size_t line() const { return line_; }
  std::size_t column() const { return column_; }
  const std::string& source_name() const { return source_name_; }

 private:
  int peek();
  void skip_whitespace();
  Json read_array();
  Json read_object();
  Json read_literal();
  std::string read_unicode_escape();
  void append_utf8(std::string& out, std::uint32_t cp);
  [[noreturn]] void fail(const std::string& message) const;

  std::streambuf* buffer_;
  std::string source_name_;
  std::size_t line_ = 1;
  std::size_t column_ = 1;
  int lookahead_ = -1;
};

std::string json_escape(std::string_view value);
std::string json_double(double value);

}  // namespace rsdiag
