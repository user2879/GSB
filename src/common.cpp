#include "acoustic/common.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace acoustic {

std::string trimCopy(std::string_view text) {
  size_t begin = 0;
  while (begin < text.size() &&
         std::isspace(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  size_t end = text.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return std::string(text.substr(begin, end - begin));
}

bool parseFiniteDouble(std::string_view text, double& value) {
  std::string token = trimCopy(text);
  if (token.empty() || token == "NA" || token == "N/A" || token == "NaN" ||
      token == "-" || token == "--" || token == "null" || token == "NULL") {
    return false;
  }
  if (!token.empty() && token.back() == '%') token.pop_back();
  char* end = nullptr;
  const char* begin = token.c_str();
  double parsed = std::strtod(begin, &end);
  if (end == begin) return false;
  while (end && *end != '\0' &&
         std::isspace(static_cast<unsigned char>(*end))) {
    ++end;
  }
  if (*end != '\0') return false;
  if (!std::isfinite(parsed)) return false;
  value = parsed;
  return true;
}

uint64_t fnv1a64(std::string_view text, uint64_t seed) {
  uint64_t hash = seed;
  for (unsigned char byte : text) {
    hash ^= static_cast<uint64_t>(byte);
    hash *= 0x100000001b3ULL;
  }
  return hash;
}

std::string formatNumber(double value, int precision) {
  if (!std::isfinite(value)) return "0";
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%.*g", precision, value);
  return buffer;
}

std::string formatTime(double epochSeconds) {
  if (!std::isfinite(epochSeconds)) return "0";
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%.6f", epochSeconds);
  return buffer;
}

std::string formatPercent(double ratio, int precision) {
  return formatNumber(ratio * 100.0, precision) + "%";
}

std::vector<std::string> splitLineFields(const std::string& line) {
  std::vector<std::string> fields;
  if (line.find(',') != std::string::npos) {
    size_t start = 0;
    while (true) {
      size_t comma = line.find(',', start);
      if (comma == std::string::npos) {
        fields.push_back(trimCopy(std::string_view(line.data() + start,
                                                   line.size() - start)));
        break;
      }
      fields.push_back(trimCopy(std::string_view(line.data() + start,
                                                 comma - start)));
      start = comma + 1;
    }
    return fields;
  }

  size_t begin = 0;
  while (begin < line.size()) {
    while (begin < line.size() &&
           std::isspace(static_cast<unsigned char>(line[begin]))) {
      ++begin;
    }
    if (begin >= line.size()) break;
    size_t end = begin;
    while (end < line.size() &&
           !std::isspace(static_cast<unsigned char>(line[end]))) {
      ++end;
    }
    fields.emplace_back(line.substr(begin, end - begin));
    begin = end;
  }
  return fields;
}

}  // namespace acoustic
