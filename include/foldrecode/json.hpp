#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace foldrecode {

class JsonValue {
 public:
  using Array = std::vector<JsonValue>;
  using Object = std::map<std::string, JsonValue>;

  JsonValue() : value_(nullptr) {}
  explicit JsonValue(std::nullptr_t) : value_(nullptr) {}
  explicit JsonValue(bool b) : value_(b) {}
  explicit JsonValue(long long i) : value_(i) {}
  explicit JsonValue(double d) : value_(d) {}
  explicit JsonValue(std::string s) : value_(std::move(s)) {}
  explicit JsonValue(const char* s) : value_(std::string(s ? s : "")) {}
  explicit JsonValue(Array a) : value_(std::move(a)) {}
  explicit JsonValue(Object o) : value_(std::move(o)) {}

  bool is_null() const { return std::holds_alternative<std::nullptr_t>(value_); }
  bool is_bool() const { return std::holds_alternative<bool>(value_); }
  bool is_int() const { return std::holds_alternative<long long>(value_); }
  bool is_double() const { return std::holds_alternative<double>(value_); }
  bool is_number() const { return is_int() || is_double(); }
  bool is_string() const { return std::holds_alternative<std::string>(value_); }
  bool is_array() const { return std::holds_alternative<Array>(value_); }
  bool is_object() const { return std::holds_alternative<Object>(value_); }

  bool as_bool(bool fallback = false) const {
    if (auto p = std::get_if<bool>(&value_)) return *p;
    return fallback;
  }
  long long as_int(long long fallback = 0) const {
    if (auto p = std::get_if<long long>(&value_)) return *p;
    if (auto p = std::get_if<double>(&value_)) return static_cast<long long>(*p);
    return fallback;
  }
  double as_double(double fallback = 0.0) const {
    if (auto p = std::get_if<double>(&value_)) return *p;
    if (auto p = std::get_if<long long>(&value_)) return static_cast<double>(*p);
    return fallback;
  }
  std::string as_string(const std::string& fallback = "") const {
    if (auto p = std::get_if<std::string>(&value_)) return *p;
    return fallback;
  }
  const Array& as_array() const {
    static const Array empty;
    if (auto p = std::get_if<Array>(&value_)) return *p;
    return empty;
  }
  const Object& as_object() const {
    static const Object empty;
    if (auto p = std::get_if<Object>(&value_)) return *p;
    return empty;
  }
  const JsonValue* find(const std::string& key) const {
    if (auto p = std::get_if<Object>(&value_)) {
      auto it = p->find(key);
      if (it != p->end()) return &it->second;
    }
    return nullptr;
  }

  std::string dump(int indent = -1) const;

  static bool parse(const std::string& text, JsonValue* out, std::string* error);

 private:
  std::variant<std::nullptr_t, bool, long long, double, std::string, Array, Object>
      value_;
};

std::string json_escape(const std::string& s);

}  // namespace foldrecode
