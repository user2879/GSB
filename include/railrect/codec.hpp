#pragma once

#include <cstdint>
#include <string>

namespace railrect {

struct EscapeResult {
  std::string text;
  bool ok = true;
  std::uint64_t error_offset = 0;
  std::string error;
};

// Decodes RailReveal backslash escapes. Offsets in errors are relative to raw.
EscapeResult decodeEscapes(const std::string& raw);

// Canonical station/line text: decode is expected to already be done.
// Performs whitespace and common full-width compatibility normalization.
std::string normalizeChineseText(const std::string& text);

bool parseLeadingInteger(const std::string& text, long long& value);
bool parseMileageMeters(const std::string& text, std::int64_t& meters);

std::string jsonEscape(const std::string& value);
std::string formatMileageKPlusM(std::int64_t meters);

}  // namespace railrect
