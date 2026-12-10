#include "seedlab/parser.hpp"

#include "seedlab/stats.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace seedlab {

namespace {

enum class Field {
  Unknown,
  Batch,
  Day,
  Date,
  StorageDays,
  Count,
  Sample,
  Temperature,
  Reference
};

Field classify_header_local(const std::string& raw_key);

std::string to_ascii_lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return text;
}

struct JsonValue {
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string string;
  std::vector<JsonValue> array;
  std::map<std::string, JsonValue> object;

  const JsonValue* find(const std::string& key) const {
    auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
  }
};

class JsonParser {
 public:
  explicit JsonParser(std::string text) : text_(std::move(text)) {}

  JsonValue parse() {
    skip_ws();
    JsonValue value = parse_value();
    skip_ws();
    if (position_ != text_.size()) throw std::runtime_error("trailing JSON data");
    return value;
  }

 private:
  std::string text_;
  std::size_t position_ = 0;

  [[noreturn]] void fail(const std::string& message) const {
    throw std::runtime_error("JSON parse error at " + std::to_string(position_) +
                             ": " + message);
  }

  char peek() const {
    if (position_ >= text_.size()) throw std::runtime_error("unexpected JSON end");
    return text_[position_];
  }

  void skip_ws() {
    while (position_ < text_.size() &&
           std::isspace(static_cast<unsigned char>(text_[position_]))) {
      ++position_;
    }
  }

  JsonValue parse_value() {
    skip_ws();
    if (position_ >= text_.size()) fail("empty value");
    const char ch = peek();
    if (ch == '{') return parse_object();
    if (ch == '[') return parse_array();
    if (ch == '"') {
      JsonValue value;
      value.type = JsonValue::Type::String;
      value.string = parse_string();
      return value;
    }
    if (ch == 't' || ch == 'f') return parse_bool();
    if (ch == 'n') return parse_null();
    return parse_number();
  }

  JsonValue parse_object() {
    JsonValue value;
    value.type = JsonValue::Type::Object;
    ++position_;
    skip_ws();
    if (peek() == '}') {
      ++position_;
      return value;
    }
    while (true) {
      skip_ws();
      if (peek() != '"') fail("expected object key");
      std::string key = parse_string();
      skip_ws();
      if (peek() != ':') fail("expected colon");
      ++position_;
      JsonValue child = parse_value();
      value.object.emplace(std::move(key), std::move(child));
      skip_ws();
      const char separator = peek();
      if (separator == ',') {
        ++position_;
        continue;
      }
      if (separator == '}') {
        ++position_;
        return value;
      }
      fail("expected comma or closing brace");
    }
  }

  JsonValue parse_array() {
    JsonValue value;
    value.type = JsonValue::Type::Array;
    ++position_;
    skip_ws();
    if (peek() == ']') {
      ++position_;
      return value;
    }
    while (true) {
      value.array.push_back(parse_value());
      skip_ws();
      const char separator = peek();
      if (separator == ',') {
        ++position_;
        continue;
      }
      if (separator == ']') {
        ++position_;
        return value;
      }
      fail("expected comma or closing bracket");
    }
  }

  std::string parse_string() {
    if (peek() != '"') fail("expected string");
    ++position_;
    std::string result;
    while (position_ < text_.size()) {
      const char ch = text_[position_++];
      if (ch == '"') return result;
      if (ch == '\\' && position_ < text_.size()) {
        const char escaped = text_[position_++];
        switch (escaped) {
          case '"': result.push_back('"'); break;
          case '\\': result.push_back('\\'); break;
          case '/': result.push_back('/'); break;
          case 'b': result.push_back('\b'); break;
          case 'f': result.push_back('\f'); break;
          case 'n': result.push_back('\n'); break;
          case 'r': result.push_back('\r'); break;
          case 't': result.push_back('\t'); break;
          case 'u': {
            if (position_ + 4 > text_.size()) fail("bad unicode escape");
            unsigned code = 0;
            for (int i = 0; i < 4; ++i) {
              const char hex = text_[position_++];
              code <<= 4;
              if (hex >= '0' && hex <= '9') code |= static_cast<unsigned>(hex - '0');
              else if (hex >= 'a' && hex <= 'f') code |= static_cast<unsigned>(hex - 'a' + 10);
              else if (hex >= 'A' && hex <= 'F') code |= static_cast<unsigned>(hex - 'A' + 10);
              else fail("bad hex digit");
            }
            if (code < 0x80) result.push_back(static_cast<char>(code));
            else if (code < 0x800) {
              result.push_back(static_cast<char>(0xC0 | (code >> 6)));
              result.push_back(static_cast<char>(0x80 | (code & 0x3F)));
            } else {
              result.push_back(static_cast<char>(0xE0 | (code >> 12)));
              result.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
              result.push_back(static_cast<char>(0x80 | (code & 0x3F)));
            }
            break;
          }
          default: result.push_back(escaped);
        }
      } else {
        result.push_back(ch);
      }
    }
    fail("unterminated string");
  }

  JsonValue parse_bool() {
    JsonValue value;
    value.type = JsonValue::Type::Bool;
    if (text_.compare(position_, 4, "true") == 0) {
      value.boolean = true;
      position_ += 4;
    } else {
      if (text_.compare(position_, 5, "false") != 0) fail("bad boolean");
      value.boolean = false;
      position_ += 5;
    }
    return value;
  }

  JsonValue parse_null() {
    if (text_.compare(position_, 4, "null") != 0) fail("bad null");
    position_ += 4;
    return JsonValue{};
  }

  JsonValue parse_number() {
    const std::size_t begin = position_;
    if (peek() == '-' || peek() == '+') ++position_;
    while (position_ < text_.size()) {
      const char ch = text_[position_];
      if (std::isdigit(static_cast<unsigned char>(ch)) || ch == '.' || ch == 'e' ||
          ch == 'E' || ch == '+' || ch == '-') {
        ++position_;
      } else {
        break;
      }
    }
    JsonValue value;
    value.type = JsonValue::Type::Number;
    value.number = std::stod(text_.substr(begin, position_ - begin));
    return value;
  }
};

std::string json_primitive_string(const JsonValue& value) {
  switch (value.type) {
    case JsonValue::Type::String: return value.string;
    case JsonValue::Type::Bool: return value.boolean ? "true" : "false";
    case JsonValue::Type::Number: {
      std::ostringstream out;
      out.precision(15);
      out << value.number;
      return out.str();
    }
    default: return {};
  }
}

void flatten_json_primitives(const JsonValue& value,
                             std::map<std::string, std::string>& kv) {
  if (value.type == JsonValue::Type::Object) {
    for (const auto& [key, child] : value.object) {
      if (child.type == JsonValue::Type::Array ||
          child.type == JsonValue::Type::Object ||
          child.type == JsonValue::Type::Null) {
        continue;
      }
      kv.emplace(normalize_key(key), json_primitive_string(child));
    }
  }
}

bool kv_has_field(const std::map<std::string, std::string>& kv, Field field);

void collect_json_observations(const JsonValue& root,
                               std::vector<std::map<std::string, std::string>>& maps) {
  if (root.type == JsonValue::Type::Array) {
    for (const JsonValue& item : root.array) collect_json_observations(item, maps);
    return;
  }
  if (root.type != JsonValue::Type::Object) return;

  std::map<std::string, std::string> own;
  flatten_json_primitives(root, own);
  if (kv_has_field(own, Field::Batch) &&
      (kv_has_field(own, Field::Count) || kv_has_field(own, Field::Sample))) {
    maps.push_back(own);
  }

  static const std::set<std::string> child_keys = {
      "records", "observations", "daily", "days", "items", "rows", "data",
      "daily_records", "observation_records", "batches"};
  for (const auto& [key, child] : root.object) {
    const std::string normalized = normalize_key(key);
    if (child.type == JsonValue::Type::Array &&
        (child_keys.count(normalized) || normalized.find("record") != std::string::npos ||
         normalized.find("observation") != std::string::npos ||
         normalized.find("day") != std::string::npos)) {
      const std::string parent_batch = [&] {
        for (const Field wanted : {Field::Batch}) {
          for (const auto& [k, v] : own) {
            if (classify_header_local(k) == wanted) return v;
          }
        }
        return std::string{};
      }();
      for (const JsonValue& item : child.array) {
        if (item.type != JsonValue::Type::Object) continue;
        std::map<std::string, std::string> child_kv;
        flatten_json_primitives(item, child_kv);
        if (!parent_batch.empty() && !kv_has_field(child_kv, Field::Batch)) {
          child_kv[normalize_key("batch_id")] = parent_batch;
        }
        if (kv_has_field(child_kv, Field::Count) || kv_has_field(child_kv, Field::Sample)) {
          maps.push_back(child_kv);
        }
        collect_json_observations(item, maps);
      }
    } else if (child.type == JsonValue::Type::Object) {
      collect_json_observations(child, maps);
    }
  }
}

void collect_json_references(const JsonValue& root,
                             std::vector<std::map<std::string, std::string>>& maps) {
  if (root.type == JsonValue::Type::Array) {
    for (const JsonValue& item : root.array) collect_json_references(item, maps);
    return;
  }
  if (root.type != JsonValue::Type::Object) return;

  std::map<std::string, std::string> own;
  flatten_json_primitives(root, own);
  if (kv_has_field(own, Field::Batch) && kv_has_field(own, Field::Reference)) {
    maps.push_back(own);
  }

  // Mapping form: {"B001": 0.82, "B002": 0.71}.
  bool looks_like_reference_map = !root.object.empty();
  for (const auto& [key, value] : root.object) {
    if (value.type != JsonValue::Type::Number) {
      looks_like_reference_map = false;
      break;
    }
  }
  if (looks_like_reference_map) {
    for (const auto& [key, value] : root.object) {
      maps.push_back({{normalize_key("batch_id"), key},
                      {normalize_key("reference_value"), json_primitive_string(value)}});
    }
  }

  for (const auto& [key, child] : root.object) {
    if (child.type == JsonValue::Type::Array || child.type == JsonValue::Type::Object) {
      collect_json_references(child, maps);
    }
  }
}

std::vector<std::string> split_delimited(const std::string& line, char delimiter) {
  std::vector<std::string> fields;
  std::string field;
  bool in_quotes = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char ch = line[i];
    if (ch == '"') {
      if (in_quotes && i + 1 < line.size() && line[i + 1] == '"') {
        field.push_back('"');
        ++i;
      } else {
        in_quotes = !in_quotes;
      }
    } else if (ch == delimiter && !in_quotes) {
      fields.push_back(trim_copy(field));
      field.clear();
    } else {
      field.push_back(ch);
    }
  }
  fields.push_back(trim_copy(field));
  return fields;
}

std::vector<std::string> split_whitespace(const std::string& line) {
  std::vector<std::string> tokens;
  std::string token;
  for (char ch : line) {
    if (std::isspace(static_cast<unsigned char>(ch))) {
      if (!token.empty()) {
        tokens.push_back(token);
        token.clear();
      }
    } else {
      token.push_back(ch);
    }
  }
  if (!token.empty()) tokens.push_back(token);
  return tokens;
}

char detect_delimiter(const std::string& header) {
  if (header.find('\t') != std::string::npos) return '\t';
  const std::size_t comma = header.find(',');
  const std::size_t semicolon = header.find(';');
  if (comma != std::string::npos &&
      (semicolon == std::string::npos || comma < semicolon)) {
    return ',';
  }
  if (semicolon != std::string::npos) return ';';
  if (header.find('|') != std::string::npos) return '|';
  return ' ';
}

std::vector<std::pair<std::string, std::string>> parse_kv_segments(const std::string& line) {
  std::vector<std::pair<std::string, std::string>> pairs;
  std::string segment;
  std::vector<std::string> segments;
  for (char ch : line) {
    if (ch == ',' || ch == ';' || ch == '|') {
      segments.push_back(segment);
      segment.clear();
    } else {
      segment.push_back(ch);
    }
  }
  segments.push_back(segment);

  for (const std::string& raw_segment : segments) {
    const std::string segment_text = trim_copy(raw_segment);
    const std::size_t separator = segment_text.find_first_of("=:");
    if (separator != std::string::npos && separator > 0) {
      std::string key = trim_copy(segment_text.substr(0, separator));
      std::string value = trim_copy(segment_text.substr(separator + 1));
      if (!key.empty() && !value.empty()) pairs.emplace_back(normalize_key(key), value);
    }
  }

  // Whitespace form: "batch_id B001 count 12 sample 50".
  if (pairs.empty()) {
    const std::vector<std::string> tokens = split_whitespace(line);
    for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
      if (classify_header_local(tokens[i]) != Field::Unknown) {
        pairs.emplace_back(normalize_key(tokens[i]), trim_copy(tokens[i + 1]));
        ++i;
      }
    }
  }
  return pairs;
}

void append_observation_map(const std::map<std::string, std::string>& kv,
                            const std::string& source, int line,
                            std::vector<Observation>& observations) {
  Observation observation = observation_from_kv(kv, source, line);
  if (observation.batch_id.empty()) observation.batch_id = "UNKNOWN";
  observation.source_order = observations.size();
  observations.push_back(std::move(observation));
}

void append_reference_map(const std::map<std::string, std::string>& kv,
                          const std::string& source, int line,
                          std::vector<ReferenceValue>& references) {
  ReferenceValue reference = reference_from_kv(kv, source, line);
  if (!reference.batch_id.empty()) {
    reference.source_line = line;
    references.push_back(std::move(reference));
  }
}

void parse_kv_text(const std::string& text, const std::string& source,
                  std::vector<Observation>& observations,
                  std::vector<ReferenceValue>& references) {
  std::istringstream input(text);
  std::string line;
  int line_number = 0;
  std::map<std::string, std::string> block;
  std::string section_batch;
  auto flush_block = [&](int current_line) {
    if (block.empty()) return;
    if (!section_batch.empty() && !kv_has_field(block, Field::Batch)) {
      block[normalize_key("batch_id")] = section_batch;
    }
    if (kv_has_field(block, Field::Reference)) {
      append_reference_map(block, source, current_line, references);
    }
    if (kv_has_field(block, Field::Count) || kv_has_field(block, Field::Sample)) {
      append_observation_map(block, source, current_line, observations);
    }
    block.clear();
  };

  while (std::getline(input, line)) {
    ++line_number;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const std::string trimmed = trim_copy(line);
    if (trimmed.empty()) {
      flush_block(line_number);
      continue;
    }
    if (trimmed[0] == '#' || trimmed[0] == '/' || trimmed == "---" ||
        trimmed == "===" || trimmed.rfind("---", 0) == 0) {
      flush_block(line_number);
      continue;
    }
    if ((trimmed.front() == '[' && trimmed.back() == ']') ||
        (trimmed.rfind("BATCH", 0) == 0 && trimmed.find_first_of("=:") != std::string::npos)) {
      const std::string inside = trimmed.front() == '[' ? trimmed.substr(1, trimmed.size() - 2)
                                                        : trimmed;
      const auto pairs = parse_kv_segments(inside);
      for (const auto& [key, value] : pairs) {
        if (classify_header_local(key) == Field::Batch) section_batch = value;
      }
      if (trimmed.front() == '[') section_batch = trim_copy(inside);
      flush_block(line_number);
      continue;
    }

    const auto pairs = parse_kv_segments(line);
    for (const auto& [key, value] : pairs) {
      if (classify_header_local(key) == Field::Batch) section_batch = value;
      block[key] = value;
    }
    if (kv_has_field(block, Field::Count) && kv_has_field(block, Field::Sample)) {
      flush_block(line_number);
    }
  }
  flush_block(line_number);
}

void parse_positional_line(const std::string& line, const std::string& source,
                           int line_number,
                           std::vector<Observation>& observations) {
  const char delimiter = detect_delimiter(line);
  std::vector<std::string> tokens =
      delimiter == ' ' ? split_whitespace(line) : split_delimited(line, delimiter);
  if (tokens.size() < 3) return;

  std::map<std::string, std::string> kv;
  kv[normalize_key("batch_id")] = tokens[0];
  std::vector<double> numbers;
  std::vector<std::string> numeric_tokens;
  for (std::size_t i = 1; i < tokens.size(); ++i) {
    bool ok = false;
    const double value = parse_double_lenient(tokens[i], &ok);
    if (ok) {
      numbers.push_back(value);
      numeric_tokens.push_back(tokens[i]);
    } else if (!tokens[i].empty()) {
      kv[normalize_key("temperature")] = tokens[i];
    }
  }

  long long chosen_count = -1;
  long long chosen_sample = -1;
  std::size_t count_index = 0;
  for (std::size_t i = 0; i < numbers.size(); ++i) {
    const long long candidate_count = static_cast<long long>(std::llround(numbers[i]));
    for (std::size_t j = i + 1; j < numbers.size(); ++j) {
      const long long candidate_sample = static_cast<long long>(std::llround(numbers[j]));
      if (candidate_sample > 0 && candidate_count >= 0 &&
          candidate_count <= candidate_sample &&
          (chosen_sample < 0 || candidate_sample < chosen_sample ||
           (candidate_sample == chosen_sample && j < count_index + 3))) {
        chosen_count = candidate_count;
        chosen_sample = candidate_sample;
        count_index = i;
      }
    }
  }
  if (chosen_sample < 0 && !numbers.empty()) {
    chosen_sample = static_cast<long long>(std::llround(numbers.back()));
    chosen_count = static_cast<long long>(std::llround(numbers.front()));
  }
  if (chosen_count >= 0 && chosen_sample > 0) {
    kv[normalize_key("germinated_count")] = std::to_string(chosen_count);
    kv[normalize_key("sample_size")] = std::to_string(chosen_sample);
  }
  if (numbers.size() >= 3) {
    kv[normalize_key("observation_day")] =
        std::to_string(static_cast<long long>(std::llround(numbers[0])));
    kv[normalize_key("storage_days")] =
        std::to_string(static_cast<long long>(std::llround(numbers[numbers.size() >= 4 ? 2 : 1])));
  }
  append_observation_map(kv, source, line_number, observations);
}

void parse_delimited_table(const std::string& text, const std::string& source,
                           std::vector<Observation>& observations,
                           std::vector<ReferenceValue>& references) {
  std::istringstream input(text);
  std::string header;
  int line_number = 0;
  while (std::getline(input, header)) {
    ++line_number;
    if (!header.empty() && header.back() == '\r') header.pop_back();
    if (!trim_copy(header).empty()) break;
  }
  if (header.empty()) return;

  const char delimiter = detect_delimiter(header);
  const std::vector<std::string> headers =
      delimiter == ' ' ? split_whitespace(header) : split_delimited(header, delimiter);
  std::vector<Field> columns(headers.size(), Field::Unknown);
  bool has_batch = false;
  bool has_value = false;
  for (std::size_t i = 0; i < headers.size(); ++i) {
    columns[i] = classify_header_local(headers[i]);
    has_batch |= columns[i] == Field::Batch;
    has_value |= columns[i] == Field::Count || columns[i] == Field::Sample ||
                 columns[i] == Field::Reference;
  }

  if (!has_batch || !has_value) {
    parse_kv_text(text, source, observations, references);
    return;
  }

  std::string line;
  while (std::getline(input, line)) {
    ++line_number;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (trim_copy(line).empty() || trim_copy(line)[0] == '#') continue;
    const std::vector<std::string> fields =
        delimiter == ' ' ? split_whitespace(line) : split_delimited(line, delimiter);
    std::map<std::string, std::string> kv;
    for (std::size_t i = 0; i < headers.size() && i < fields.size(); ++i) {
      if (columns[i] != Field::Unknown) {
        kv[normalize_key(headers[i])] = fields[i];
      }
    }
    if (kv_has_field(kv, Field::Reference) && !kv_has_field(kv, Field::Count) &&
        !kv_has_field(kv, Field::Sample)) {
      append_reference_map(kv, source, line_number, references);
    } else if (kv_has_field(kv, Field::Count) || kv_has_field(kv, Field::Sample)) {
      if (kv_has_field(kv, Field::Reference)) {
        append_reference_map(kv, source, line_number, references);
      }
      append_observation_map(kv, source, line_number, observations);
    } else if (fields.size() >= 3) {
      parse_positional_line(line, source, line_number, observations);
    }
  }
}

std::string read_text_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw std::runtime_error("cannot open input file: " + path.string());
  std::ostringstream buffer;
  buffer << input.rdbuf();
  std::string text = buffer.str();
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  return text;
}

bool looks_like_json(const std::string& text) {
  for (char ch : text) {
    if (std::isspace(static_cast<unsigned char>(ch))) continue;
    return ch == '{' || ch == '[';
  }
  return false;
}

void parse_json_text(const std::string& text, const std::string& source,
                     std::vector<Observation>& observations,
                     std::vector<ReferenceValue>& references) {
  const std::vector<std::string> lines = [&] {
    std::vector<std::string> result;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) result.push_back(line);
    return result;
  }();

  bool jsonl = false;
  for (const std::string& line : lines) {
    const std::string trimmed = trim_copy(line);
    if (trimmed.rfind('{', 0) == 0) {
      jsonl = true;
      break;
    }
  }

  if (jsonl) {
    int line_number = 0;
    for (const std::string& line : lines) {
      ++line_number;
      const std::string trimmed = trim_copy(line);
      if (trimmed.empty()) continue;
      try {
        JsonValue root = JsonParser(trimmed).parse();
        std::vector<std::map<std::string, std::string>> maps;
        collect_json_observations(root, maps);
        for (const auto& kv : maps) append_observation_map(kv, source, line_number, observations);
        std::vector<std::map<std::string, std::string>> ref_maps;
        collect_json_references(root, ref_maps);
        for (const auto& kv : ref_maps) append_reference_map(kv, source, line_number, references);
      } catch (const std::exception&) {
        parse_kv_text(line, source, observations, references);
      }
    }
    return;
  }

  JsonValue root = JsonParser(text).parse();
  std::vector<std::map<std::string, std::string>> maps;
  collect_json_observations(root, maps);
  for (const auto& kv : maps) append_observation_map(kv, source, 1, observations);
  std::vector<std::map<std::string, std::string>> ref_maps;
  collect_json_references(root, ref_maps);
  for (const auto& kv : ref_maps) append_reference_map(kv, source, 1, references);
}

bool has_data_extension(const std::filesystem::path& path) {
  const std::string extension = to_ascii_lower(path.extension().string());
  static const std::set<std::string> extensions = {
      ".txt", ".csv", ".tsv", ".json", ".jsonl", ".ndjson", ".dat", ".log"};
  return extensions.count(extension) != 0;
}

bool skip_directory_name(const std::string& name) {
  static const std::set<std::string> names = {
      ".git", "build", "build-debug", "build-release", "node_modules",
      "__pycache__", ".venv", "venv", "dist", "seedlab-output", "output"};
  if (names.count(name) != 0) return true;
  return name.rfind("build-", 0) == 0;
}

}  // namespace

std::string normalize_key(std::string key) {
  std::string result;
  result.reserve(key.size());
  for (std::size_t i = 0; i < key.size(); ++i) {
    const unsigned char ch = static_cast<unsigned char>(key[i]);
    if (std::isalnum(ch)) {
      result.push_back(static_cast<char>(std::tolower(ch)));
    } else if (ch >= 0x80) {
      result.push_back(key[i]);
    }
  }
  return result;
}

std::string trim_copy(const std::string& text) {
  std::size_t begin = 0;
  while (begin < text.size() &&
         std::isspace(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  std::size_t end = text.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return text.substr(begin, end - begin);
}

std::string csv_escape(const std::string& value) {
  if (value.find_first_of(",\"\n\r\t") == std::string::npos) return value;
  std::string result = "\"";
  for (char ch : value) {
    if (ch == '"') result.push_back('"');
    result.push_back(ch);
  }
  result.push_back('"');
  return result;
}

bool is_reference_path(const std::filesystem::path& path) {
  const std::string name = to_ascii_lower(path.filename().string());
  static const std::vector<std::string> markers = {
      "reference", "ref_", "ref.", "_ref", "groundtruth", "ground_truth",
      "truth", "independent", "参考", "复核", "全量"};
  for (const std::string& marker : markers) {
    if (name.find(marker) != std::string::npos) return true;
  }
  return false;
}

DiscoveredInputs discover_inputs(const std::vector<std::filesystem::path>& inputs,
                                 const std::vector<std::filesystem::path>& explicit_references) {
  DiscoveredInputs discovered;

  std::vector<std::filesystem::path> input_candidates;
  auto collect_data_files = [](const std::filesystem::path& root,
                              std::vector<std::filesystem::path>& output) {
    std::error_code error;
    if (!std::filesystem::exists(root, error)) return;
    if (std::filesystem::is_regular_file(root, error)) {
      output.push_back(root);
      return;
    }
    if (!std::filesystem::is_directory(root, error)) return;

    for (auto it = std::filesystem::recursive_directory_iterator(
             root, std::filesystem::directory_options::skip_permission_denied, error);
         it != std::filesystem::recursive_directory_iterator(); ++it) {
      if (it->is_directory()) {
        if (skip_directory_name(it->path().filename().string())) {
          it.disable_recursion_pending();
        }
        continue;
      }
      if (it->is_regular_file() && has_data_extension(it->path())) {
        output.push_back(it->path());
      }
    }
  };

  for (const auto& input : inputs) collect_data_files(input, input_candidates);
  std::sort(input_candidates.begin(), input_candidates.end(),
            [](const auto& a, const auto& b) { return a.string() < b.string(); });
  for (const auto& path : input_candidates) {
    if (is_reference_path(path)) discovered.references.push_back(path);
    else discovered.observations.push_back(path);
  }

  for (const auto& reference : explicit_references) {
    std::error_code reference_error;
    if (std::filesystem::is_regular_file(reference, reference_error)) {
      discovered.references.push_back(reference);
      continue;
    }
    if (!std::filesystem::is_directory(reference, reference_error)) continue;

    std::vector<std::filesystem::path> directory_files;
    collect_data_files(reference, directory_files);
    std::vector<std::filesystem::path> reference_files;
    for (const auto& path : directory_files) {
      if (is_reference_path(path)) reference_files.push_back(path);
    }
    if (reference_files.empty()) reference_files = std::move(directory_files);
    for (const auto& path : reference_files) {
      discovered.references.push_back(path);
    }
  }

  std::sort(discovered.observations.begin(), discovered.observations.end(),
            [](const auto& a, const auto& b) { return a.string() < b.string(); });
  std::sort(discovered.references.begin(), discovered.references.end(),
            [](const auto& a, const auto& b) { return a.string() < b.string(); });
  discovered.references.erase(
      std::unique(discovered.references.begin(), discovered.references.end()),
      discovered.references.end());
  return discovered;
}

namespace {

Field classify_header_local(const std::string& raw_key) {
  const std::string key = normalize_key(raw_key);
  if (key.empty()) return Field::Unknown;

  struct AliasGroup {
    Field field;
    std::vector<std::string> aliases;
  };
  static const std::vector<AliasGroup> groups = {
      {Field::Batch, {"batchid", "batchno", "batchcode", "batchnumber", "seedbatch",
                      "batch", "lotid", "lotno", "lot", "批次编号", "批次号", "批次",
                      "种子批次", "批号", "批编号"}},
      {Field::Reference, {"referencevalue", "referenceviability", "reference", "refvalue",
                         "groundtruth", "groundtruthvalue", "trueviability", "truevalue",
                         "independentreference", "fullreviewreference", "ref", "truth",
                         "活力参考值", "全量复核参考值", "独立全量复核参考值", "参考值",
                         "复核参考值", "全量复核", "真实活力", "标准值"}},
      {Field::Count, {"germinatedcount", "germinationcount", "germcount",
                      "germinationnumber", "germinatedseeds", "sproutcount",
                      "sproutedcount", "germinated", "germination", "count",
                      "发芽计数", "发芽数量", "发芽数", "发芽率计数", "萌发计数",
                      "萌发数", "出芽计数", "计数"}},
      {Field::Sample, {"samplesize", "samplecount", "samplinggrains", "samplingcount",
                       "samples", "samplegrains", "seedcount", "seeds", "numberofseeds",
                       "totalseeds", "ngrains", "n", "粒数", "抽样粒数", "抽样数量",
                       "样本粒数", "样本数", "抽检粒数", "抽检数量", "取样粒数", "播种粒数",
                       "抽样样本数"}},
      {Field::StorageDays, {"cumulativestoragedays", "cumulativesavedays",
                            "storagedays", "storageage", "storageduration", "savedays",
                            "累计保存天数", "累计存储天数", "保存天数", "贮藏天数", "存放天数"}},
      {Field::Date, {"observationdate", "recorddate", "testingdate", "testdate",
                     "samplingdate", "date", "观察日期", "观测日期", "测定日期",
                     "记录日期", "采样日期", "日期"}},
      {Field::Day, {"observationday", "obsday", "dayindex", "daynumber", "dayno",
                    "recordday", "testday", "day", "sequence", "seq", "index",
                    "observationindex", "观测日", "观察日", "观测天数", "日期序号", "序号", "天"}},
      {Field::Temperature, {"temperatureband", "temperaturegrade", "temperaturelevel",
                            "temperature", "tempband", "temp", "测定温度档", "温度档",
                            "测定温度", "温度等级", "温度区间", "温度"}},
  };

  static const std::unordered_map<std::string, Field> exact_aliases = [] {
    std::unordered_map<std::string, Field> table;
    table.reserve(256);
    for (const AliasGroup& group : groups) {
      for (const std::string& alias : group.aliases) {
        table.emplace(normalize_key(alias), group.field);
      }
    }
    return table;
  }();

  const auto exact_match = exact_aliases.find(key);
  if (exact_match != exact_aliases.end()) return exact_match->second;

  Field best = Field::Unknown;
  int best_score = 0;
  for (const AliasGroup& group : groups) {
    for (const std::string& alias : group.aliases) {
      int score = 0;
      if (key == alias) score = 10000 + static_cast<int>(alias.size());
      else if (alias.size() >= 2 && key.find(alias) != std::string::npos) {
        score = 100 + static_cast<int>(alias.size());
      }
      if (score > best_score) {
        best_score = score;
        best = group.field;
      }
    }
  }
  return best;
}

bool kv_has_field(const std::map<std::string, std::string>& kv, Field field) {
  for (const auto& [key, value] : kv) {
    if (!value.empty() && classify_header_local(key) == field) return true;
  }
  return false;
}

std::string get_kv_value(const std::map<std::string, std::string>& kv, Field field) {
  std::string best;
  int best_score = -1;
  for (const auto& [key, value] : kv) {
    if (classify_header_local(key) != field || value.empty()) continue;
    const int score = static_cast<int>(key.size());
    if (score > best_score) {
      best_score = score;
      best = value;
    }
  }
  return best;
}

}  // namespace

Observation observation_from_kv(const std::map<std::string, std::string>& kv,
                                 const std::string& source, int line) {
  Observation observation;
  observation.source = source;
  observation.source_line = line;
  observation.batch_id = trim_copy(get_kv_value(kv, Field::Batch));
  observation.temperature = trim_copy(get_kv_value(kv, Field::Temperature));
  observation.date = trim_copy(get_kv_value(kv, Field::Date));

  bool ok = false;
  const std::string day_text = get_kv_value(kv, Field::Day);
  if (!day_text.empty()) {
    const long long day_value = parse_integer_lenient(day_text, &ok);
    if (ok && day_value >= 0 && day_value <= 100000) {
      observation.has_day = true;
      observation.day = day_value;
    } else {
      const int ordinal = parse_date_ordinal(day_text);
      if (ordinal > 0) {
        observation.has_day = true;
        observation.day = ordinal;
        if (observation.date.empty()) observation.date = day_text;
      }
    }
  }
  if (observation.date.empty()) {
    const std::string date_text = get_kv_value(kv, Field::Date);
    if (!date_text.empty()) observation.date = date_text;
  }
  if (!observation.date.empty() && !observation.has_day) {
    const int ordinal = parse_date_ordinal(observation.date);
    if (ordinal > 0) {
      observation.has_day = true;
      observation.day = ordinal;
    }
  }

  const std::string storage_text = get_kv_value(kv, Field::StorageDays);
  if (!storage_text.empty()) {
    const long long storage = parse_integer_lenient(storage_text, &ok);
    if (ok && storage >= 0 && storage <= 100000) {
      observation.has_storage_days = true;
      observation.storage_days = storage;
      if (!observation.has_day) {
        observation.has_day = true;
        observation.day = storage;
      }
    }
  }

  const std::string count_text = get_kv_value(kv, Field::Count);
  if (!count_text.empty()) {
    observation.germinated = parse_integer_lenient(count_text, &ok);
    if (!ok) observation.germinated = -1;
  }
  const std::string sample_text = get_kv_value(kv, Field::Sample);
  if (!sample_text.empty()) {
    observation.sample_size = parse_integer_lenient(sample_text, &ok);
    if (!ok || observation.sample_size <= 0) observation.sample_size = -1;
  }

  for (const auto& [key, value] : kv) {
    if (classify_header_local(key) == Field::Unknown) {
      observation.attributes[key] = value;
    }
  }
  return observation;
}

ReferenceValue reference_from_kv(const std::map<std::string, std::string>& kv,
                                 const std::string& source, int line) {
  ReferenceValue reference;
  reference.source = source;
  reference.source_line = line;
  reference.batch_id = trim_copy(get_kv_value(kv, Field::Batch));
  const std::string value_text = get_kv_value(kv, Field::Reference);
  bool ok = false;
  double value = parse_double_lenient(value_text, &ok);
  if (!ok) value = std::numeric_limits<double>::quiet_NaN();
  if (std::isfinite(value) && value > 1.0 && value <= 100.0) value /= 100.0;
  reference.value = clamp01(value);
  return reference;
}

LoadedData load_data(const std::vector<std::filesystem::path>& observation_paths,
                     const std::vector<std::filesystem::path>& reference_paths) {
  LoadedData data;
  auto parse_file = [&](const std::filesystem::path& path, bool reference_file) {
    const std::string text = read_text_file(path);
    const std::string source = path.string();
    const std::string extension = to_ascii_lower(path.extension().string());
    if (extension == ".json" || extension == ".jsonl" || extension == ".ndjson" ||
        looks_like_json(text)) {
      parse_json_text(text, source, data.observations, data.references);
    } else if (reference_file || is_reference_path(path)) {
      parse_delimited_table(text, source, data.observations, data.references);
    } else {
      parse_delimited_table(text, source, data.observations, data.references);
    }
  };

  for (const auto& path : observation_paths) parse_file(path, false);
  for (const auto& path : reference_paths) parse_file(path, true);

  for (std::size_t i = 0; i < data.observations.size(); ++i) {
    data.observations[i].source_order = i;
  }
  return data;
}

}  // namespace seedlab
