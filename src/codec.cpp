#include "railrect/codec.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>

namespace railrect {

namespace {

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool parseHex4(const std::string& s, std::size_t pos, std::uint32_t& value) {
  if (pos + 4 > s.size()) return false;
  value = 0;
  for (int i = 0; i < 4; ++i) {
    int digit = hexValue(s[pos + i]);
    if (digit < 0) return false;
    value = (value << 4) | static_cast<std::uint32_t>(digit);
  }
  return true;
}

bool parseHex8(const std::string& s, std::size_t pos, std::uint32_t& value) {
  if (pos + 8 > s.size()) return false;
  value = 0;
  for (int i = 0; i < 8; ++i) {
    int digit = hexValue(s[pos + i]);
    if (digit < 0) return false;
    value = (value << 4) | static_cast<std::uint32_t>(digit);
  }
  return true;
}

void appendUtf8(std::string& out, std::uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

std::string trimAscii(const std::string& text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
  return text.substr(begin, end - begin);
}

bool isAsciiWhitespace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

bool decodeUtf8Codepoint(const std::string& s, std::size_t& pos, std::uint32_t& cp) {
  unsigned char first = static_cast<unsigned char>(s[pos]);
  if (first < 0x80) {
    cp = first;
    ++pos;
    return true;
  }
  int length = 0;
  if ((first & 0xE0) == 0xC0) length = 2;
  else if ((first & 0xF0) == 0xE0) length = 3;
  else if ((first & 0xF8) == 0xF0) length = 4;
  else return false;
  if (pos + length > s.size()) return false;
  cp = first & (0x7F >> length);
  for (int i = 1; i < length; ++i) {
    unsigned char continuation = static_cast<unsigned char>(s[pos + i]);
    if ((continuation & 0xC0) != 0x80) return false;
    cp = (cp << 6) | (continuation & 0x3F);
  }
  pos += static_cast<std::size_t>(length);
  return true;
}

bool isWhitespaceCodepoint(std::uint32_t cp) {
  return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\v' ||
         cp == '\f' || cp == 0x3000;
}

}  // namespace

EscapeResult decodeEscapes(const std::string& raw) {
  EscapeResult result;
  std::string& out = result.text;
  out.reserve(raw.size());

  for (std::size_t i = 0; i < raw.size();) {
    char current = raw[i];
    if (current != '\\') {
      std::size_t run_begin = i;
      while (i < raw.size() && raw[i] != '\\') ++i;
      out.append(raw.data() + run_begin, i - run_begin);
      continue;
    }

    if (i + 1 >= raw.size()) {
      result.ok = false;
      result.error_offset = i;
      result.error = "dangling backslash escape";
      return result;
    }

    char escape = raw[i + 1];
    switch (escape) {
      case '\\': out.push_back('\\'); i += 2; break;
      case '"': out.push_back('"'); i += 2; break;
      case '\'': out.push_back('\''); i += 2; break;
      case '|': out.push_back('|'); i += 2; break;
      case 'n': out.push_back('\n'); i += 2; break;
      case 't': out.push_back('\t'); i += 2; break;
      case 'r': out.push_back('\r'); i += 2; break;
      case '0': out.push_back('\0'); i += 2; break;
      case 'u': {
        std::uint32_t cp = 0;
        if (!parseHex4(raw, i + 2, cp)) {
          result.ok = false;
          result.error_offset = i;
          result.error = "malformed \\uXXXX escape";
          return result;
        }
        if (cp >= 0xD800 && cp <= 0xDBFF) {
          std::size_t lowEscape = i + 6;
          std::uint32_t low = 0;
          if (lowEscape + 6 <= raw.size() && raw[lowEscape] == '\\' &&
              raw[lowEscape + 1] == 'u' && parseHex4(raw, lowEscape + 2, low) &&
              low >= 0xDC00 && low <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            i = lowEscape + 6;
          } else {
            result.ok = false;
            result.error_offset = i;
            result.error = "unpaired UTF-16 high surrogate";
            return result;
          }
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
          result.ok = false;
          result.error_offset = i;
          result.error = "unexpected UTF-16 low surrogate";
          return result;
        } else {
          i += 6;
        }
        appendUtf8(out, cp);
        break;
      }
      case 'U': {
        std::uint32_t cp = 0;
        if (!parseHex8(raw, i + 2, cp) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
          result.ok = false;
          result.error_offset = i;
          result.error = "malformed \\Uxxxxxxxx escape";
          return result;
        }
        appendUtf8(out, cp);
        i += 10;
        break;
      }
      default:
        result.ok = false;
        result.error_offset = i;
        result.error = "illegal backslash escape \\" + std::string(1, escape);
        return result;
    }
  }

  return result;
}

std::string normalizeChineseText(const std::string& text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && isAsciiWhitespace(text[begin])) ++begin;
  while (end > begin && isAsciiWhitespace(text[end - 1])) --end;

  bool has_non_ascii = false;
  for (std::size_t i = begin; i < end; ++i) {
    if (static_cast<unsigned char>(text[i]) >= 0x80) {
      has_non_ascii = true;
      break;
    }
  }

  if (!has_non_ascii) {
    std::string normalized;
    normalized.reserve(end - begin);
    bool previous_space = true;
    for (std::size_t i = begin; i < end; ++i) {
      if (isAsciiWhitespace(text[i])) {
        if (!previous_space) normalized.push_back(' ');
        previous_space = true;
      } else {
        normalized.push_back(text[i]);
        previous_space = false;
      }
    }
    return normalized;
  }

  std::string decoded = text.substr(begin, end - begin);
  std::string normalized;
  normalized.reserve(decoded.size());

  bool previousSpace = true;
  std::size_t pos = 0;
  while (pos < decoded.size()) {
    std::uint32_t cp = 0;
    std::size_t before = pos;
    if (!decodeUtf8Codepoint(decoded, pos, cp)) {
      normalized.push_back(decoded[before]);
      ++pos;
      previousSpace = false;
      continue;
    }

    if (cp >= 0xFF01 && cp <= 0xFF5E) {
      cp -= 0xFEE0;
    } else if (cp == 0x3000) {
      cp = ' ';
    }

    if (isWhitespaceCodepoint(cp)) {
      if (!previousSpace) normalized.push_back(' ');
      previousSpace = true;
    } else {
      appendUtf8(normalized, cp);
      previousSpace = false;
    }
  }
  while (!normalized.empty() && normalized.back() == ' ') normalized.pop_back();
  return normalized;
}

bool parseLeadingInteger(const std::string& text, long long& value) {
  std::size_t pos = 0;
  while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
  bool negative = false;
  if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) {
    negative = text[pos] == '-';
    ++pos;
  }
  std::size_t digitsBegin = pos;
  long long magnitude = 0;
  while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) {
    magnitude = magnitude * 10 + (text[pos] - '0');
    ++pos;
  }
  if (pos == digitsBegin) return false;
  value = negative ? -magnitude : magnitude;
  return true;
}

bool parseMileageMeters(const std::string& input, std::int64_t& meters) {
  std::string text = trimAscii(input);
  if (text.empty()) return false;

  if (text.size() >= 2) {
    char last = static_cast<char>(std::tolower(static_cast<unsigned char>(text.back())));
    if (last == 'm') text.pop_back();
  }
  text = trimAscii(text);
  if (text.empty()) return false;

  std::size_t plus = text.find('+');
  std::size_t kmPos = 0;
  bool hasK = (text[0] == 'K' || text[0] == 'k');
  if (hasK) kmPos = 1;

  long long kilometers = 0;
  long long meterPart = 0;

  if (plus != std::string::npos) {
    std::string kmText = text.substr(kmPos, plus - kmPos);
    std::string mText = text.substr(plus + 1);
    if (!parseLeadingInteger(kmText, kilometers) || kilometers < 0) return false;
    if (!parseLeadingInteger(mText, meterPart) || meterPart < 0 || meterPart >= 1000) {
      return false;
    }
  } else if (hasK) {
    std::string kmText = text.substr(1);
    if (!parseLeadingInteger(kmText, kilometers) || kilometers < 0) return false;
  } else {
    long long plain_meters = 0;
    if (!parseLeadingInteger(text, plain_meters) || plain_meters < 0) return false;
    meters = static_cast<std::int64_t>(plain_meters);
    return true;
  }

  meters = static_cast<std::int64_t>(kilometers) * 1000 + meterPart;
  return true;
}

std::string jsonEscape(const std::string& value) {
  std::string out;
  out.reserve(value.size() + 8);
  for (unsigned char c : value) {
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
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
          out += buffer;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}

std::string formatMileageKPlusM(std::int64_t meters) {
  if (meters < 0) return std::to_string(meters);
  std::int64_t kilometers = meters / 1000;
  int remainder = static_cast<int>(meters % 1000);
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "K%lld+%03d",
                static_cast<long long>(kilometers), remainder);
  return buffer;
}

}  // namespace railrect
