#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace gsb {

inline std::string trimAscii(std::string_view input) {
  std::size_t begin = 0;
  std::size_t end = input.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(input[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(input[end - 1]))) --end;
  return std::string(input.substr(begin, end - begin));
}

inline std::string normalizeHeader(std::string_view input) {
  std::string result;
  result.reserve(input.size());
  std::size_t begin = 0;
  if (input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xEF &&
      static_cast<unsigned char>(input[1]) == 0xBB &&
      static_cast<unsigned char>(input[2]) == 0xBF) {
    begin = 3;
  }
  for (std::size_t i = begin; i < input.size(); ++i) {
    unsigned char ch = static_cast<unsigned char>(input[i]);
    if (ch < 0x80) {
      if (std::isalnum(ch)) {
        result.push_back(static_cast<char>(std::tolower(ch)));
      }
      continue;
    }
    result.push_back(static_cast<char>(ch));
  }
  return result;
}

inline char detectDelimiter(const std::string& line) {
  std::array<std::size_t, 3> counts{0, 0, 0};
  const char candidates[3] = {',', '\t', ';'};
  bool quoted = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char ch = line[i];
    if (ch == '"') {
      if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
        ++i;
      } else {
        quoted = !quoted;
      }
      continue;
    }
    if (quoted) continue;
    for (std::size_t c = 0; c < 3; ++c) {
      if (ch == candidates[c]) ++counts[c];
    }
  }
  const auto best = std::max_element(counts.begin(), counts.end());
  if (*best == 0) return ',';
  return candidates[static_cast<std::size_t>(best - counts.begin())];
}

inline void parseDelimitedLine(const std::string& line, char delimiter,
                               std::vector<std::string>& fields) {
  fields.clear();
  std::string field;
  bool quoted = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char ch = line[i];
    if (quoted) {
      if (ch == '"') {
        if (i + 1 < line.size() && line[i + 1] == '"') {
          field.push_back('"');
          ++i;
        } else {
          quoted = false;
        }
      } else {
        field.push_back(ch);
      }
    } else if (ch == '"') {
      quoted = true;
    } else if (ch == delimiter) {
      fields.push_back(trimAscii(field));
      field.clear();
    } else if (ch != '\r') {
      field.push_back(ch);
    }
  }
  fields.push_back(trimAscii(field));
}

class DelimitedReader {
 public:
  explicit DelimitedReader(const std::string& path) : stream_(path) {
    if (!stream_) throw std::runtime_error("cannot open input file: " + path);
  }

  bool next(std::string& line) {
    while (std::getline(stream_, line)) {
      ++line_number_;
      if (line_number_ == 1 && line.size() >= 3 &&
          static_cast<unsigned char>(line[0]) == 0xEF &&
          static_cast<unsigned char>(line[1]) == 0xBB &&
          static_cast<unsigned char>(line[2]) == 0xBF) {
        line.erase(0, 3);
      }
      if (!trimAscii(line).empty()) return true;
    }
    return false;
  }

  std::uint64_t lineNumber() const { return line_number_; }

 private:
  std::ifstream stream_;
  std::uint64_t line_number_ = 0;
};

}  // namespace gsb
