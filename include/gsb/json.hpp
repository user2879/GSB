#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace gsb {

struct JsonValue {
  enum class Kind { Null, Bool, Number, String, Array, Object };

  Kind kind = Kind::Null;
  bool boolean = false;
  std::string number_text;
  std::string string_value;
  std::vector<JsonValue> array;
  std::map<std::string, JsonValue> object;

  bool isNull() const { return kind == Kind::Null; }
  bool isBool() const { return kind == Kind::Bool; }
  bool isNumber() const { return kind == Kind::Number; }
  bool isString() const { return kind == Kind::String; }
  bool isArray() const { return kind == Kind::Array; }
  bool isObject() const { return kind == Kind::Object; }

  const JsonValue* find(std::string_view key) const;
  bool asUint64(uint64_t& value) const;
  bool asInt64(int64_t& value) const;
  bool asDouble(double& value) const;
};

bool parseJson(std::string_view text, JsonValue& value, std::string& error);
std::string jsonEscape(std::string_view text);
std::string formatDouble(double value);

}
