#include "bridge/text.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <filesystem>

namespace bridge {

std::string_view trim_view(std::string_view text) noexcept {
  std::size_t begin = 0;
  while (begin < text.size() &&
         std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
    ++begin;
  }
  std::size_t end = text.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
    --end;
  }
  return text.substr(begin, end - begin);
}

std::string trim_copy(std::string_view text) {
  const std::string_view trimmed = trim_view(text);
  return std::string(trimmed);
}

std::string lower_ascii(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

std::string normalize_name(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool previous_space = false;
  for (const unsigned char raw : text) {
    if (raw < 0x80U) {
      const char c = static_cast<char>(std::tolower(raw));
      if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
        out.push_back(c);
        previous_space = false;
      } else if (!previous_space) {
        out.push_back('_');
        previous_space = true;
      }
    } else {
      out.push_back(static_cast<char>(raw));
      previous_space = false;
    }
  }
  while (!out.empty() && out.back() == '_') {
    out.pop_back();
  }
  return out;
}

bool parse_double(std::string_view text, double& value) noexcept {
  text = trim_view(text);
  if (text.empty()) {
    return false;
  }
  if (text.front() == '"' && text.back() == '"' && text.size() >= 2) {
    text = text.substr(1, text.size() - 2);
  }
  const char* first = text.data();
  const char* last = text.data() + text.size();
  auto result = std::from_chars(first, last, value);
  if (result.ec == std::errc{} && result.ptr == last) {
    return true;
  }
  std::string copy(text);
  char* end = nullptr;
  errno = 0;
  value = std::strtod(copy.c_str(), &end);
  return errno == 0 && end == copy.c_str() + copy.size();
}

bool parse_uint64(std::string_view text, std::uint64_t& value) noexcept {
  text = trim_view(text);
  if (text.empty()) {
    return false;
  }
  const char* first = text.data();
  const char* last = text.data() + text.size();
  const auto result = std::from_chars(first, last, value);
  return result.ec == std::errc{} && result.ptr == last;
}

bool is_comment_or_blank(std::string_view line) noexcept {
  line = trim_view(line);
  if (line.empty()) {
    return true;
  }
  return line.front() == '#' ||
         (line.size() >= 2 && line[0] == '/' && line[1] == '/');
}

char detect_delimiter(std::string_view line) noexcept {
  std::size_t commas = 0;
  std::size_t tabs = 0;
  std::size_t semicolons = 0;
  bool quoted = false;
  for (const char c : line) {
    if (c == '"') {
      quoted = !quoted;
    } else if (!quoted && c == ',') {
      ++commas;
    } else if (!quoted && c == '\t') {
      ++tabs;
    } else if (!quoted && c == ';') {
      ++semicolons;
    }
  }
  if (commas >= tabs && commas >= semicolons && commas > 0) {
    return ',';
  }
  if (tabs >= semicolons && tabs > 0) {
    return '\t';
  }
  if (semicolons > 0) {
    return ';';
  }
  return ' ';
}

void split_fields(std::string_view line, char delimiter,
                  std::vector<std::string_view>& fields) {
  fields.clear();
  if (delimiter == ' ') {
    std::size_t pos = 0;
    while (pos < line.size()) {
      while (pos < line.size() &&
             std::isspace(static_cast<unsigned char>(line[pos])) != 0) {
        ++pos;
      }
      if (pos >= line.size()) {
        break;
      }
      const std::size_t begin = pos;
      while (pos < line.size() &&
             std::isspace(static_cast<unsigned char>(line[pos])) == 0) {
        ++pos;
      }
      fields.push_back(line.substr(begin, pos - begin));
    }
    return;
  }

  std::size_t begin = 0;
  bool quoted = false;
  for (std::size_t pos = 0; pos <= line.size(); ++pos) {
    const char c = pos < line.size() ? line[pos] : delimiter;
    if (c == '"') {
      quoted = !quoted;
    }
    if (c == delimiter && !quoted) {
      std::string_view field = line.substr(begin, pos - begin);
      field = trim_view(field);
      if (field.size() >= 2 && field.front() == '"' && field.back() == '"') {
        field = field.substr(1, field.size() - 2);
      }
      fields.push_back(field);
      begin = pos + 1;
    }
  }
}

std::string file_stem(const std::string& path) {
  return std::filesystem::path(path).stem().string();
}

}  // namespace bridge
