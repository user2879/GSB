#include "acoustic/parse.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <unordered_map>

namespace acoustic {

int Archive::stateId(const std::string& label) const {
  for (int i = 0; i < static_cast<int>(labels.size()); ++i) {
    if (labels[i] == label) return i;
  }
  return -1;
}

namespace {

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return value;
}

bool containsCi(const std::string& haystack, const std::string& needle) {
  return lowerAscii(haystack).find(lowerAscii(needle)) != std::string::npos;
}

TimeParse parseIsoTime(const std::string& token) {
  TimeParse result;
  std::string text = token;
  for (char& ch : text) {
    if (ch == 'T') ch = ' ';
  }

  int year = 0, month = 0, day = 0;
  int hour = 0, minute = 0;
  double second = 0.0;
  int matched = std::sscanf(text.c_str(), "%d-%d-%d %d:%d:%lf",
                            &year, &month, &day, &hour, &minute, &second);
  if (matched < 3) return result;
  if (matched < 5) {
    hour = 0;
    minute = 0;
  }
  if (matched < 6) second = 0.0;

  std::tm tm{};
  tm.tm_year = year - 1900;
  tm.tm_mon = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min = minute;
  tm.tm_sec = static_cast<int>(std::floor(second));
  time_t utc = timegm(&tm);
  if (utc == static_cast<time_t>(-1)) return result;

  double seconds = static_cast<double>(utc) + std::fmod(second, 1.0);

  bool hasZone = !text.empty() && text.back() == 'Z';
  double offsetSeconds = 0.0;
  if (!hasZone) {
    size_t zonePos = text.find_last_of("+-");
    if (zonePos != std::string::npos && zonePos > 10) {
      int sign = text[zonePos] == '+' ? 1 : -1;
      int zh = 0, zm = 0;
      if (std::sscanf(text.c_str() + zonePos + 1, "%d:%d", &zh, &zm) >= 1) {
        offsetSeconds = sign * (zh * 3600.0 + zm * 60.0);
        hasZone = true;
      }
    }
  }
  if (text.back() == 'Z') hasZone = true;
  if (hasZone) seconds -= offsetSeconds;
  result.ok = true;
  result.seconds = seconds;
  return result;
}

}  // namespace

DurationParse parseDurationToken(const std::string& token,
                                 const std::string& forcedUnit) {
  DurationParse result;
  std::string text = trimCopy(token);
  if (text.empty() || text == "NA" || text == "N/A" || text == "-" ||
      text == "--" || text == "null" || text == "NULL" || text == "缺失") {
    result.missing = true;
    result.ok = true;
    return result;
  }

  std::string lower = lowerAscii(text);
  double scale = 1.0;
  std::string unit;
  if (lower.find("ms") != std::string::npos || lower.find("毫秒") != std::string::npos) {
    scale = 1.0 / 1000.0;
    unit = "ms";
  } else if (lower.find("us") != std::string::npos || lower.find("µs") != std::string::npos ||
             lower.find("微秒") != std::string::npos) {
    scale = 1.0 / 1'000'000.0;
    unit = "us";
  } else if (lower.find("min") != std::string::npos || lower.find("分钟") != std::string::npos) {
    scale = 60.0;
    unit = "min";
  } else if (lower.find("s") != std::string::npos || lower.find("秒") != std::string::npos) {
    scale = 1.0;
    unit = "s";
  }

  std::string numericText = text;
  for (const char* suffix : {"ms", "us", "min", "s", "毫秒", "微秒", "分钟", "秒"}) {
    size_t pos = lower.find(suffix);
    if (pos != std::string::npos) numericText = text.substr(0, pos);
  }
  numericText = trimCopy(numericText);
  double value = 0.0;
  if (!parseFiniteDouble(numericText, value)) return result;

  if (forcedUnit == "ms") scale = 1.0 / 1000.0;
  else if (forcedUnit == "us") scale = 1.0 / 1'000'000.0;
  else if (forcedUnit == "s") scale = 1.0;
  else if (forcedUnit == "min") scale = 60.0;

  result.ok = true;
  result.value = value * scale;  // Normalized to seconds.
  result.unit = unit;
  return result;
}

TimeParse parseTimeToken(const std::string& token) {
  std::string text = trimCopy(token);
  if (text.empty()) return {};

  double numeric = 0.0;
  if (parseFiniteDouble(text, numeric)) {
    TimeParse result;
    result.ok = true;
    double seconds = numeric;
    if (numeric > 1.0e14) seconds = numeric / 1.0e6;
    else if (numeric > 1.0e11) seconds = numeric / 1.0e3;
    result.seconds = seconds;
    return result;
  }
  return parseIsoTime(text);
}

TimeParse parseQueryTime(const std::string& token) {
  return parseTimeToken(token);
}

bool parseArchiveFile(const std::string& path, Archive& archive) {
  std::ifstream input(path);
  if (!input) {
    archive.error = "cannot open archive: " + path;
    return false;
  }

  std::unordered_map<std::string, int> position;
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::string trimmed = trimCopy(line);
    if (trimmed.empty() || trimmed[0] == '#') continue;

    std::vector<std::string> fields = splitLineFields(line);
    if (fields.size() == 1 && fields[0].find('=') != std::string::npos) {
      size_t eq = fields[0].find('=');
      fields = {trimCopy(fields[0].substr(0, eq)), trimCopy(fields[0].substr(eq + 1))};
    }

    std::string label;
    std::vector<double> numbers;
    for (const std::string& field : fields) {
      std::string value = trimCopy(field);
      double number = 0.0;
      if (parseFiniteDouble(value, number)) {
        numbers.push_back(number);
      } else if (label.empty() && !value.empty()) {
        label = value;
      }
    }
    if (label.empty() || numbers.empty()) continue;

    double share = 0.0;
    for (double number : numbers) {
      if (number >= 0.0 && number <= 1.000001) {
        share = number;
        break;
      }
    }
    if (share == 0.0) {
      share = numbers.back();
      if (share > 1.5) share /= 100.0;
    } else if (share > 1.0) {
      share = 1.0;
    }

    auto it = position.find(label);
    if (it == position.end()) {
      position[label] = static_cast<int>(archive.labels.size());
      archive.labels.push_back(label);
      archive.shares.push_back(share);
      archive.states.push_back({label, share});
    } else {
      archive.shares[it->second] += share;
      archive.states[it->second].share += share;
    }
  }

  if (archive.labels.empty()) {
    archive.error = "archive contains no state share rows: " + path;
    return false;
  }

  double sum = 0.0;
  for (double share : archive.shares) sum += share;
  if (sum > 1.5) {
    for (double& share : archive.shares) share /= sum;
    for (auto& state : archive.states) state.share = archive.shares[&state - &archive.states[0]];
  } else if (sum > 0.0 && std::abs(sum - 1.0) > 0.02) {
    for (double& share : archive.shares) share /= sum;
    for (size_t i = 0; i < archive.states.size(); ++i) {
      archive.states[i].share = archive.shares[i];
    }
  }
  archive.valid = true;
  return true;
}

bool looksLikeAnomalyState(const std::string& label,
                          const std::vector<std::string>& explicitLabels) {
  for (const std::string& explicitLabel : explicitLabels) {
    if (label == explicitLabel || lowerAscii(label) == lowerAscii(explicitLabel)) {
      return true;
    }
  }
  static const std::array<const char*, 10> keywords = {
      "异常", "冲击", "故障", "报警", "告警", "anomal", "impact",
      "shock", "fault", "alarm"};
  for (const char* keyword : keywords) {
    if (containsCi(label, keyword)) return true;
  }
  return false;
}

}  // namespace acoustic
