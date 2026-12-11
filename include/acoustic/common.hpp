#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace acoustic {

std::string trimCopy(std::string_view text);
bool parseFiniteDouble(std::string_view text, double& value);
uint64_t fnv1a64(std::string_view text, uint64_t seed = 0xcbf29ce484222325ULL);
std::string formatNumber(double value, int precision = 6);
std::string formatTime(double epochSeconds);
std::string formatPercent(double ratio, int precision = 3);

std::vector<std::string> splitLineFields(const std::string& line);

}  // namespace acoustic
