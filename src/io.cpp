#include "diffraction/io.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <locale>
#include <sstream>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace diffraction {

namespace {

namespace fs = std::filesystem;

std::string trim(const std::string& value) {
  std::size_t first = 0;
  while (first < value.size() && std::isspace(static_cast<unsigned char>(value[first]))) ++first;
  std::size_t last = value.size();
  while (last > first && std::isspace(static_cast<unsigned char>(value[last - 1]))) --last;
  return value.substr(first, last - first);
}

bool parseNumberField(const Json& object, std::initializer_list<std::string_view> keys,
                      double& out) {
  for (std::string_view key : keys) {
    if (const Json* value = object.find(key); value != nullptr && value->isNumber()) {
      out = value->number;
      return true;
    }
  }
  return false;
}

bool parseReferenceRecord(const Json& root, std::vector<ReferenceCandidate>& candidates,
                          std::string& index_id, std::string& error) {
  if (!root.isObject()) {
    error = "reference record must be an object";
    return false;
  }
  const Json* id = root.find("index_id");
  if (id == nullptr) id = root.find("indexId");
  if (id == nullptr) id = root.find("id");
  if (id == nullptr || !id->isString() || id->string.empty()) {
    error = "reference record has no index identifier";
    return false;
  }
  index_id = id->string;

  const Json* list = root.find("candidates");
  if (list == nullptr) list = root.find("matches");
  if (list == nullptr) list = root.find("reflections");
  if (list == nullptr || !list->isArray()) {
    error = "reference candidates must be an array";
    return false;
  }
  candidates.clear();
  candidates.reserve(list->array.size());
  std::unordered_set<std::string> seen_reflections;
  seen_reflections.reserve(list->array.size() * 2 + 1);
  for (const Json& item : list->array) {
    if (!item.isObject()) {
      error = "reference candidate must be an object";
      return false;
    }
    const Json* reflection = item.find("reflection_id");
    if (reflection == nullptr) reflection = item.find("candidate_id");
    if (reflection == nullptr) reflection = item.find("id");
    if (reflection == nullptr || !reflection->isString() || reflection->string.empty()) {
      error = "reference candidate has no reflection identifier";
      return false;
    }
    double score = 0.0;
    if (!parseNumberField(item, {"score", "value", "distance"}, score) || !std::isfinite(score)) {
      error = "reference candidate has no finite score";
      return false;
    }
    if (!seen_reflections.insert(reflection->string).second) {
      error = "duplicate reflection identifier in reference: " + reflection->string;
      return false;
    }
    candidates.push_back(ReferenceCandidate{reflection->string, score});
  }
  return true;
}

void addReferenceRecord(Json&& record,
                        std::unordered_map<std::string, std::vector<ReferenceCandidate>>& out,
                        std::string& error) {
  std::vector<ReferenceCandidate> candidates;
  std::string index_id;
  std::string local_error;
  if (!parseReferenceRecord(record, candidates, index_id, local_error)) {
    if (error.empty()) error = local_error;
    return;
  }
  if (out.find(index_id) != out.end()) {
    if (error.empty()) error = "duplicate index identifier in reference: " + index_id;
    return;
  }
  out.emplace(std::move(index_id), std::move(candidates));
}

bool collectAndParseObject(std::string& object_text, std::size_t ordinal,
                           const RecordCallback& callback) {
  Json record;
  std::string parse_error;
  if (!parseJson(object_text, record, parse_error)) {
    callback(Json{}, ordinal, parse_error);
    return true;
  }
  callback(std::move(record), ordinal, "");
  return true;
}

}  // namespace

bool forEachJsonRecord(const std::string& path, const RecordCallback& callback,
                       std::string& error) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    error = "cannot open input file: " + path;
    return false;
  }
  input.seekg(0, std::ios::end);
  const std::streamoff size = input.tellg();
  input.seekg(0, std::ios::beg);
  if (size <= 0) {
    error = "input file is empty: " + path;
    return false;
  }

  char first = 0;
  while (input.get(first)) {
    if (!std::isspace(static_cast<unsigned char>(first))) break;
  }
  input.clear();
  input.seekg(0, std::ios::beg);

  std::size_t ordinal = 0;
  if (first == '[') {
    std::string object_text;
    std::vector<char> stack;
    bool in_string = false;
    bool escaped = false;
    bool inside_object = false;
    char ch = 0;
    while (input.get(ch)) {
      if (!inside_object) {
        if (ch == '{') {
          inside_object = true;
          object_text.clear();
          object_text.push_back(ch);
          stack.clear();
          stack.push_back('{');
          in_string = false;
          escaped = false;
        }
        continue;
      }
      object_text.push_back(ch);
      if (in_string) {
        if (escaped) {
          escaped = false;
        } else if (ch == '\\') {
          escaped = true;
        } else if (ch == '"') {
          in_string = false;
        }
        continue;
      }
      if (ch == '"') {
        in_string = true;
      } else if (ch == '{' || ch == '[') {
        stack.push_back(ch);
      } else if (ch == '}' || ch == ']') {
        if (stack.empty() || ((stack.back() == '{' && ch != '}') ||
                              (stack.back() == '[' && ch != ']'))) {
          error = "malformed top-level JSON array";
          return false;
        }
        stack.pop_back();
        if (stack.empty()) {
          inside_object = false;
          ++ordinal;
          if (!collectAndParseObject(object_text, ordinal, callback)) return false;
        }
      }
    }
    if (inside_object || !stack.empty()) {
      error = "unterminated object in top-level JSON array";
      return false;
    }
  } else {
    std::string line;
    while (std::getline(input, line)) {
      ++ordinal;
      const std::string cleaned = trim(line);
      if (cleaned.empty()) continue;
      Json record;
      std::string parse_error;
      if (!parseJson(cleaned, record, parse_error)) {
        callback(Json{}, ordinal, parse_error);
        continue;
      }
      callback(std::move(record), ordinal, "");
    }
  }
  if (ordinal == 0) {
    error = "input file contains no records: " + path;
    return false;
  }
  return true;
}

bool loadReferenceFile(const std::string& path,
                       std::unordered_map<std::string, std::vector<ReferenceCandidate>>& out,
                       std::string& error) {
  out.clear();
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    error = "cannot open reference file: " + path;
    return false;
  }
  std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  if (trim(content).empty()) {
    error = "reference file is empty: " + path;
    return false;
  }

  Json root;
  std::string parse_error;
  if (parseJson(content, root, parse_error)) {
    if (root.isArray()) {
      for (Json& record : root.array) addReferenceRecord(std::move(record), out, error);
    } else if (root.isObject() && root.find("indices") != nullptr &&
               root.find("indices")->isArray()) {
      for (const Json& record : root.find("indices")->array) {
        Json copy = record;
        addReferenceRecord(std::move(copy), out, error);
      }
    } else {
      addReferenceRecord(std::move(root), out, error);
    }
    if (!error.empty()) return false;
    return !out.empty();
  }

  input.clear();
  input.seekg(0, std::ios::beg);
  out.clear();
  std::string line;
  std::size_t line_number = 0;
  while (std::getline(input, line)) {
    ++line_number;
    const std::string cleaned = trim(line);
    if (cleaned.empty()) continue;
    Json record;
    std::string line_error;
    if (!parseJson(cleaned, record, line_error)) {
      error = "reference line " + std::to_string(line_number) + ": " + line_error;
      return false;
    }
    addReferenceRecord(std::move(record), out, error);
    if (!error.empty()) return false;
  }
  return !out.empty();
}

bool resolveInputPath(std::string& path, std::string& error) {
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    error = "input path does not exist: " + path;
    return false;
  }
  if (fs::is_regular_file(path, ec)) return true;
  if (!fs::is_directory(path, ec)) {
    error = "input path is neither a file nor a directory: " + path;
    return false;
  }
  const std::vector<std::string> preferred = {"corpus.jsonl", "indices.jsonl",
                                              "diffraction.jsonl", "corpus.json"};
  for (const std::string& name : preferred) {
    const fs::path candidate = fs::path(path) / name;
    if (fs::is_regular_file(candidate, ec)) {
      path = candidate.string();
      return true;
    }
  }
  std::vector<fs::path> candidates;
  for (const auto& entry : fs::directory_iterator(path, ec)) {
    if (!entry.is_regular_file()) continue;
    const std::string name = entry.path().filename().string();
    if (entry.path().extension() == ".json" || entry.path().extension() == ".jsonl") {
      if (name.find("reference") != std::string::npos || name.find("golden") != std::string::npos) {
        continue;
      }
      candidates.push_back(entry.path());
    }
  }
  std::sort(candidates.begin(), candidates.end());
  if (!candidates.empty()) {
    path = candidates.front().string();
    return true;
  }
  error = "no corpus JSON/JSONL file found in directory: " + path;
  return false;
}

bool discoverReferencePath(const std::string& input_path, std::string& reference_path) {
  std::error_code ec;
  fs::path directory = fs::path(input_path).parent_path();
  if (directory.empty()) directory = ".";
  const std::vector<std::string> names = {"reference.jsonl", "reference.json",
                                          "golden.jsonl", "golden.json"};
  for (const std::string& name : names) {
    const fs::path candidate = directory / name;
    if (fs::is_regular_file(candidate, ec)) {
      reference_path = candidate.string();
      return true;
    }
  }
  return false;
}

std::string escapeJsonString(std::string_view value) {
  std::string out;
  out.reserve(value.size() + 8);
  static constexpr char hex[] = "0123456789abcdef";
  for (unsigned char ch : value) {
    switch (ch) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (ch < 0x20) {
          out += "\\u00";
          out.push_back(hex[ch >> 4]);
          out.push_back(hex[ch & 0x0f]);
        } else {
          out.push_back(static_cast<char>(ch));
        }
    }
  }
  return out;
}

std::string formatDouble(double value) {
  if (!std::isfinite(value)) return "null";
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::setprecision(17) << value;
  return out.str();
}

}  // namespace diffraction
