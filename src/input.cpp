#include "input.hpp"

#include "csv.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <tuple>
#include <unordered_set>

namespace gsb {
namespace {

constexpr std::uint32_t kInvalidBatch = std::numeric_limits<std::uint32_t>::max();

bool containsAny(const std::string& value,
                 const std::vector<std::string>& needles) {
  for (const auto& needle : needles) {
    if (value.find(needle) != std::string::npos) return true;
  }
  return false;
}

bool isMissingEffortText(const std::string& value) {
  if (value.empty()) return true;
  std::string lower = value;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  static const std::unordered_set<std::string> missing = {
      "na", "n/a", "nan", "null", "none", "nil", "-", "--", "?", ".", "missing",
      "空", "缺失"};
  return missing.count(lower) != 0;
}

std::optional<double> parseEffort(const std::string& value) {
  if (isMissingEffortText(value)) return std::nullopt;
  std::string cleaned;
  cleaned.reserve(value.size());
  for (char ch : value) {
    if (ch == ',' || ch == ' ') continue;
    cleaned.push_back(ch);
  }
  try {
    std::size_t consumed = 0;
    const double result = std::stod(cleaned, &consumed);
    if (consumed != cleaned.size() || !std::isfinite(result)) return std::nullopt;
    return result;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::optional<double> parseProportion(const std::string& value) {
  if (value.empty()) return std::nullopt;
  const auto percent_ascii = value.find('%');
  const bool has_percent =
      percent_ascii != std::string::npos ||
      value.find("\xEF\xBC\x85") != std::string::npos;  // full-width percent sign
  std::string numeric = value;
  const auto cut = numeric.find_first_of("%");
  if (cut != std::string::npos) numeric.resize(cut);
  const auto fullwidth = numeric.find("\xEF\xBC\x85");
  if (fullwidth != std::string::npos) numeric.resize(fullwidth);
  auto parsed = parseEffort(numeric);
  if (!parsed.has_value()) return std::nullopt;
  double result = *parsed;
  if (has_percent || result > 1.5) result /= 100.0;
  return result;
}

std::uint32_t daysFromCivil(int year, unsigned month, unsigned day) {
  year -= month <= 2;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(year - era * 400);
  const int adjusted_month = static_cast<int>(month) + (month > 2 ? -3 : 9);
  const unsigned doy =
      static_cast<unsigned>((153 * adjusted_month + 2) / 5) + day - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<std::uint32_t>(era * 146097 + static_cast<int>(doe) - 719468);
}

bool parseUnsigned(std::string_view value, int& out) {
  if (value.empty()) return false;
  int result = 0;
  const auto end = value.data() + value.size();
  const auto parsed = std::from_chars(value.data(), end, result);
  if (parsed.ec != std::errc() || parsed.ptr != end) return false;
  out = result;
  return true;
}

std::vector<std::string> splitValues(const std::string& value) {
  std::vector<std::string> result;
  std::string current;
  for (char ch : value) {
    if (ch == ';' || ch == '|') {
      result.push_back(trimAscii(current));
      current.clear();
    } else {
      current.push_back(ch);
    }
  }
  result.push_back(trimAscii(current));
  if (result.size() == 1) return result;
  bool any_nonempty = false;
  for (const auto& part : result) any_nonempty = any_nonempty || !part.empty();
  return any_nonempty ? result : std::vector<std::string>{value};
}

enum class StatusClass { Valid, Invalid, Marking };

StatusClass classifyStatus(const std::string& raw) {
  const std::string value = normalizeHeader(raw);
  if (value.empty()) return StatusClass::Valid;
  if (value == "0" || value == "false" || value == "f" || value == "no" ||
      value == "n" || value == "无效" || value == "删除" || value == "剔除") {
    return StatusClass::Invalid;
  }
  if (value == "1" || value == "true" || value == "t" || value == "yes" ||
      value == "y" || value == "r" || value == "有效" || value == "重捕") {
    return StatusClass::Valid;
  }
  if (containsAny(value, {"marked", "banded", "initialmark", "firstmark",
                          "marking", "release", "标记", "首标", "放归"}) &&
      !containsAny(value, {"recapt", "重捕", "resight", "capture"})) {
    return StatusClass::Marking;
  }
  if (containsAny(value, {"invalid", "reject", "exclude", "missing", "void",
                          "deleted", "error", "unmarked", "dead", "mortality",
                          "recovery", "notrecapture", "nonrecapture", "无效",
                          "剔除", "死亡", "回收", "非重捕"})) {
    return StatusClass::Invalid;
  }
  return StatusClass::Valid;
}

struct HeaderMap {
  bool has_header = false;
  std::vector<std::string> names;
  std::vector<std::string> normalized;
  int ring = -1;
  int batch = -1;
  int first_mark_date = -1;
  int round_date = -1;
  int effort = -1;
  int status = -1;
  int round_id = -1;
  struct WideColumn {
    int column = -1;
    int effort_column = -1;
    int status_column = -1;
    int round_number = 0;
    std::uint32_t fixed_date = 0;
  };
  std::vector<WideColumn> wide_dates;
};

std::vector<int> extractNumbers(const std::string& value) {
  std::vector<int> result;
  int current = -1;
  for (char ch : value) {
    if (ch >= '0' && ch <= '9') {
      current = (current < 0 ? 0 : current * 10) + (ch - '0');
    } else if (current >= 0) {
      result.push_back(current);
      current = -1;
    }
  }
  if (current >= 0) result.push_back(current);
  return result;
}

bool looksLikeRingHeader(const std::string& value) {
  static const std::vector<std::string> exact = {
      "ring",       "ringid",      "band",       "bandid",      "birdid",
      "bird",       "individualid", "individual", "animalid",    "id",
      "环号",       "个体环号",     "鸟环号",      "个体编号",     "个体标识"};
  for (const auto& alias : exact) {
    if (value == alias) return true;
  }
  return containsAny(value, {"ringid", "bandid", "individualid", "birdring",
                             "ringnumber", "bandnumber", "ringno", "bandno",
                             "环号", "个体编号", "环志号"});
}

bool looksLikeBatchHeader(const std::string& value) {
  static const std::vector<std::string> exact = {
      "batch", "batchid", "cohort", "cohortid", "fledgingbatch",
      "fledgingbatchid", "brood", "broodid", "羽化批次", "批次", "批次编号"};
  for (const auto& alias : exact) {
    if (value == alias) return true;
  }
  return containsAny(value, {"batchid", "cohortid", "fledgingbatch", "hatchbatch",
                             "fledgebatch", "batchcode", "cohortcode", "羽化批次"});
}

bool looksLikeDateHeader(const std::string& value) {
  return containsAny(value, {"date", "日期", "时间"});
}

bool looksLikeFirstMarkHeader(const std::string& value) {
  return containsAny(value, {"firstmark", "initialmark", "markdate", "bandingdate",
                             "首标", "首次标记", "标记日期", "环志日期"});
}

bool looksLikeEffortHeader(const std::string& value) {
  return containsAny(value, {"effort", "nethour", "nethours", "nethr", "nettinghour",
                             "网时", "努力量", "网次努力", "网次"});
}

bool looksLikeStatusHeader(const std::string& value) {
  static const std::vector<std::string> exact = {
      "status", "recordstatus", "disposition", "state", "valid", "结果", "状态",
      "记录状态"};
  for (const auto& alias : exact) {
    if (value == alias) return true;
  }
  return containsAny(value, {"recordstatus", "recordstate", "status", "状态",
                             "记录状态", "结果"});
}

bool looksLikeRoundIdHeader(const std::string& value) {
  if (containsAny(value, {"roundid", "roundno", "roundnumber", "轮次编号"})) {
    return true;
  }
  return value == "round" || value == "轮次";
}

HeaderMap buildHeaderMap(const std::vector<std::string>& names,
                         char delimiter) {
  HeaderMap map;
  map.names = names;
  map.normalized.reserve(names.size());
  for (const auto& name : names) map.normalized.push_back(normalizeHeader(name));

  for (std::size_t i = 0; i < map.normalized.size(); ++i) {
    const auto& value = map.normalized[i];
    if (!value.empty()) {
      map.has_header = true;
      break;
    }
  }
  if (!map.has_header) return map;

  for (std::size_t i = 0; i < map.normalized.size(); ++i) {
    const auto& value = map.normalized[i];
    if (map.ring < 0 && looksLikeRingHeader(value)) map.ring = static_cast<int>(i);
    if (map.batch < 0 && looksLikeBatchHeader(value)) map.batch = static_cast<int>(i);
    if (map.first_mark_date < 0 && looksLikeFirstMarkHeader(value)) {
      map.first_mark_date = static_cast<int>(i);
    }
    if (map.round_id < 0 && looksLikeRoundIdHeader(value)) {
      map.round_id = static_cast<int>(i);
    }
    if (map.effort < 0 && looksLikeEffortHeader(value)) {
      map.effort = static_cast<int>(i);
    }
    if (map.status < 0 && looksLikeStatusHeader(value)) {
      map.status = static_cast<int>(i);
    }
  }

  // Generic long-format date column. A round-number column is not a date column.
  for (std::size_t i = 0; i < map.normalized.size(); ++i) {
    const auto& value = map.normalized[i];
    if (static_cast<int>(i) == map.first_mark_date || looksLikeEffortHeader(value) ||
        looksLikeStatusHeader(value) || looksLikeRingHeader(value) ||
        looksLikeBatchHeader(value) || looksLikeRoundIdHeader(value)) {
      continue;
    }
    if (looksLikeDateHeader(value) &&
        !containsAny(value, {"firstmark", "initialmark", "banding", "首标",
                             "首次标记", "环志"})) {
      map.round_date = static_cast<int>(i);
      break;
    }
  }

  if (map.round_date < 0) {
    for (std::size_t i = 0; i < map.normalized.size(); ++i) {
      const auto& value = map.normalized[i];
      if (containsAny(value, {"recapturedate", "recdate", "rounddate", "capturedate",
                              "eventdate", "observationdate", "重捕日期", "轮次日期"})) {
        map.round_date = static_cast<int>(i);
        break;
      }
    }
  }

  std::vector<HeaderMap::WideColumn> candidates;
  for (std::size_t i = 0; i < map.normalized.size(); ++i) {
    const auto& value = map.normalized[i];
    if (static_cast<int>(i) == map.first_mark_date || looksLikeEffortHeader(value) ||
        looksLikeStatusHeader(value)) {
      continue;
    }
    if (looksLikeRingHeader(value) || looksLikeBatchHeader(value)) continue;
    const bool explicit_round = containsAny(
        value, {"round", "recapture", "capture", "轮次", "重捕", "网次"});
    const auto numbers = extractNumbers(value);
    std::uint32_t fixed_date = 0;
    const bool date_label = parseDateValue(map.names[i], fixed_date);
    if (!explicit_round && !date_label) continue;
    if (explicit_round && numbers.empty() && !looksLikeDateHeader(value)) continue;
    HeaderMap::WideColumn column;
    column.column = static_cast<int>(i);
    column.fixed_date = fixed_date;
    column.round_number = numbers.empty() ? static_cast<int>(candidates.size() + 1)
                                          : numbers.front();
    candidates.push_back(column);
  }

  // A single generic "date" column is long format, not a one-column wide table.
  if (!(candidates.size() == 1 && map.round_date == candidates.front().column &&
        !containsAny(map.normalized[static_cast<std::size_t>(candidates.front().column)],
                     {"round", "recapture", "轮次", "重捕"}))) {
    map.wide_dates = std::move(candidates);
  }

  for (auto& date_column : map.wide_dates) {
    const auto numbers = extractNumbers(map.normalized[static_cast<std::size_t>(
        date_column.column)]);
    for (std::size_t i = 0; i < map.normalized.size(); ++i) {
      if (!looksLikeEffortHeader(map.normalized[i])) continue;
      const auto effort_numbers = extractNumbers(map.normalized[i]);
      if (effort_numbers == numbers) {
        date_column.effort_column = static_cast<int>(i);
        break;
      }
    }
    for (std::size_t i = 0; i < map.normalized.size(); ++i) {
      if (!looksLikeStatusHeader(map.normalized[i])) continue;
      const auto status_numbers = extractNumbers(map.normalized[i]);
      if (status_numbers == numbers) {
        date_column.status_column = static_cast<int>(i);
        break;
      }
    }
  }
  std::sort(map.wide_dates.begin(), map.wide_dates.end(),
            [](const auto& a, const auto& b) {
              if (a.round_number != b.round_number) {
                return a.round_number < b.round_number;
              }
              return a.column < b.column;
            });
  (void)delimiter;
  return map;
}

std::string fieldAt(const std::vector<std::string>& fields, int index) {
  if (index < 0 || static_cast<std::size_t>(index) >= fields.size()) return {};
  return fields[static_cast<std::size_t>(index)];
}

}  // namespace

bool parseDateValue(const std::string& input, std::uint32_t& out) {
  const std::string value = trimAscii(input);
  if (value.empty()) return false;

  std::string date_part = value;
  const auto space = date_part.find_first_of(" T");
  if (space != std::string::npos && space >= 8) date_part.resize(space);

  std::vector<int> parts;
  std::string current;
  auto flush_number = [&]() {
    if (current.empty()) return;
    int number = 0;
    if (parseUnsigned(current, number)) parts.push_back(number);
    current.clear();
  };
  for (char raw_ch : date_part) {
    const unsigned char ch = static_cast<unsigned char>(raw_ch);
    if (ch >= '0' && ch <= '9') {
      current.push_back(raw_ch);
    } else if (ch == '-' || ch == '/' || ch == '.' || ch == ' ' || ch == 'T') {
      flush_number();
    } else if (ch >= 0x80) {
      // UTF-8 Chinese date separators (年/月/日) arrive as several bytes.
      flush_number();
    } else {
      return false;
    }
  }
  flush_number();

  int year = 0;
  int month = 0;
  int day = 0;
  if (parts.size() == 1 && date_part.size() == 8) {
    year = parts[0] / 10000;
    month = (parts[0] / 100) % 100;
    day = parts[0] % 100;
  } else if (parts.size() >= 3) {
    if (parts[0] > 31) {
      year = parts[0];
      month = parts[1];
      day = parts[2];
    } else {
      month = parts[0];
      day = parts[1];
      year = parts[2];
      if (year < 100) year += 2000;
    }
  } else if (parts.size() == 1 && parts[0] >= 20000 && parts[0] <= 90000) {
    // Excel's 1900 date system, with the usual 1899-12-30 epoch.
    const long long epoch_day = static_cast<long long>(parts[0]) - 25569LL;
    if (epoch_day < 0 || epoch_day > std::numeric_limits<std::uint32_t>::max()) {
      return false;
    }
    out = static_cast<std::uint32_t>(epoch_day);
    return true;
  } else {
    return false;
  }

  if (year < 1900 || year > 2200 || month < 1 || month > 12 || day < 1 ||
      day > 31) {
    return false;
  }
  static const std::array<unsigned, 12> month_days = {
      31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  unsigned max_day = month_days[static_cast<std::size_t>(month - 1)];
  const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
  if (month == 2 && leap) max_day = 29;
  if (static_cast<unsigned>(day) > max_day) return false;
  out = daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
  return true;
}

RecordLoadResult loadRecords(const std::string& path, char forced_delimiter) {
  RecordLoadResult result;
  DelimitedReader reader(path);
  std::string line;
  if (!reader.next(line)) return result;

  const char delimiter =
      forced_delimiter == '\0' ? detectDelimiter(line) : forced_delimiter;
  std::vector<std::string> first_fields;
  parseDelimitedLine(line, delimiter, first_fields);

  bool first_is_header = false;
  for (const auto& field : first_fields) {
    const auto normalized = normalizeHeader(field);
    std::uint32_t parsed_header_date = 0;
    if (looksLikeRingHeader(normalized) || looksLikeBatchHeader(normalized) ||
        looksLikeFirstMarkHeader(normalized) || looksLikeEffortHeader(normalized) ||
        looksLikeStatusHeader(normalized) ||
        (looksLikeDateHeader(normalized) &&
         !parseDateValue(field, parsed_header_date))) {
      first_is_header = true;
      break;
    }
  }

  HeaderMap map;
  std::vector<std::string> fields;
  if (first_is_header) {
    map = buildHeaderMap(first_fields, delimiter);
    if (map.ring < 0 && !first_fields.empty()) map.ring = 0;
    if (map.batch < 0 && first_fields.size() > 1) map.batch = 1;
    if (map.first_mark_date < 0 && first_fields.size() > 2) map.first_mark_date = 2;
    if (map.round_date < 0 && map.wide_dates.empty() && first_fields.size() > 3) {
      map.round_date = 3;
    }
    if (map.effort < 0 && first_fields.size() > 4) map.effort = 4;
    if (map.status < 0 && first_fields.size() > 5) map.status = 5;
  } else {
    map.ring = 0;
    map.batch = 1;
    map.first_mark_date = 2;
    map.round_date = 3;
    map.effort = 4;
    map.status = 5;
    fields = std::move(first_fields);
  }

  std::unordered_map<std::string, std::uint32_t> ring_index;
  std::vector<std::uint8_t> ring_valid_seen;
  std::unordered_set<std::uint64_t> seen_individual_day;
  seen_individual_day.reserve(200000);

  auto getBatch = [&](const std::string& raw_id) -> std::uint32_t {
    if (raw_id.empty()) return kInvalidBatch;
    const auto it = result.batch_index.find(raw_id);
    if (it != result.batch_index.end()) return it->second;
    const std::uint32_t index = static_cast<std::uint32_t>(result.batches.size());
    result.batches.emplace_back();
    result.batches.back().id = raw_id;
    result.batches.back().index = index;
    result.batch_index.emplace(raw_id, index);
    return index;
  };

  auto addExclusion = [&](std::uint32_t batch_index, ExclusionReason reason,
                          std::uint64_t count = 1) {
    if (batch_index == kInvalidBatch) {
      result.unassigned_exclusions.add(reason, count);
    } else {
      result.batches[batch_index].exclusions.add(reason, count);
    }
  };

  auto processRow = [&](const std::vector<std::string>& row_fields) {
    ++result.total_records;
    const std::string ring = trimAscii(fieldAt(row_fields, map.ring));
    const std::string batch_id = trimAscii(fieldAt(row_fields, map.batch));
    std::uint32_t batch_index = kInvalidBatch;
    if (batch_id.empty()) {
      addExclusion(batch_index, ExclusionReason::MissingBatch);
    } else {
      batch_index = getBatch(batch_id);
    }
    if (ring.empty()) {
      addExclusion(batch_index, ExclusionReason::MissingRing);
      return;
    }

    std::uint32_t ring_id = 0;
    auto ring_it = ring_index.find(ring);
    if (ring_it == ring_index.end()) {
      ring_id = static_cast<std::uint32_t>(ring_index.size());
      ring_index.emplace(ring, ring_id);
      ring_valid_seen.push_back(0);
      if (batch_index != kInvalidBatch) ++result.batches[batch_index].marked_individuals;
    } else {
      ring_id = ring_it->second;
    }

    if (batch_index != kInvalidBatch) {
      auto& batch = result.batches[batch_index];
      ++batch.rows;
      std::uint32_t first_mark = 0;
      if (parseDateValue(fieldAt(row_fields, map.first_mark_date), first_mark)) {
        if (batch.first_mark_date == 0 || first_mark < batch.first_mark_date) {
          batch.first_mark_date = first_mark;
        }
      }
    }

    const std::string row_status = fieldAt(row_fields, map.status);
    const std::string base_effort_text = fieldAt(row_fields, map.effort);

    std::vector<std::tuple<std::string, std::string, std::string>>
        date_effort_status;
    if (!map.wide_dates.empty()) {
      for (const auto& wide : map.wide_dates) {
        const std::string dates = fieldAt(row_fields, wide.column);
        if (dates.empty()) continue;
        const std::string efforts =
            fieldAt(row_fields, wide.effort_column >= 0 ? wide.effort_column : map.effort);
        const std::string status =
            fieldAt(row_fields, wide.status_column >= 0 ? wide.status_column : map.status);
        const auto date_values = splitValues(dates);
        const auto effort_values = splitValues(efforts);
        const auto status_values = splitValues(status);
        for (std::size_t i = 0; i < date_values.size(); ++i) {
          const std::string effort_value =
              i < effort_values.size() ? effort_values[i] : effort_values.front();
          const std::string status_value =
              status.empty()
                  ? row_status
                  : (i < status_values.size() ? status_values[i]
                                              : status_values.front());
          date_effort_status.emplace_back(date_values[i], effort_value, status_value);
        }
      }
      if (date_effort_status.empty()) {
        if (batch_index != kInvalidBatch) ++result.batches[batch_index].marking_rows;
        ++result.skipped_marking_records;
        ++result.rows_without_recapture_date;
        return;
      }
    } else {
      const std::string dates = fieldAt(row_fields, map.round_date);
      if (dates.empty()) {
        if (batch_index != kInvalidBatch) ++result.batches[batch_index].marking_rows;
        ++result.skipped_marking_records;
        ++result.rows_without_recapture_date;
        return;
      }
      const auto date_values = splitValues(dates);
      const auto effort_values = splitValues(base_effort_text);
      for (std::size_t i = 0; i < date_values.size(); ++i) {
        const std::string effort_value =
            i < effort_values.size() ? effort_values[i] : effort_values.front();
        date_effort_status.emplace_back(date_values[i], effort_value, row_status);
      }
    }

    for (const auto& [date_text, effort_text, event_status] : date_effort_status) {
      if (date_text.empty()) continue;
      std::uint32_t date = 0;
      if (!parseDateValue(date_text, date)) {
        addExclusion(batch_index, ExclusionReason::InvalidDate);
        continue;
      }

      RoundAggregate* round = nullptr;
      if (batch_index != kInvalidBatch) {
        auto& batch = result.batches[batch_index];
        auto& aggregate = batch.rounds[date];
        aggregate.date = date;
        ++aggregate.records;
        batch.first_round_date = std::min(batch.first_round_date, date);
        batch.last_round_date = std::max(batch.last_round_date, date);
        round = &aggregate;
      }

      const std::uint64_t daily_key =
          (static_cast<std::uint64_t>(ring_id) << 32) | date;
      const bool duplicate = !seen_individual_day.insert(daily_key).second;
      if (duplicate) {
        addExclusion(batch_index, ExclusionReason::DuplicateSameDay);
        if (batch_index != kInvalidBatch) ++result.batches[batch_index].duplicate_excluded;
        continue;
      }

      const auto effort = parseEffort(effort_text);
      if (round != nullptr && effort.has_value() && *effort >= 0.05) {
        round->notePlannedEffort(*effort);
      }

      const StatusClass event_status_class = classifyStatus(event_status);
      if (event_status_class == StatusClass::Marking) {
        if (batch_index != kInvalidBatch) ++result.batches[batch_index].marking_rows;
        ++result.skipped_marking_records;
        continue;
      }
      if (event_status_class == StatusClass::Invalid) {
        addExclusion(batch_index, ExclusionReason::InvalidStatus);
        continue;
      }

      if (!effort.has_value()) {
        addExclusion(batch_index, ExclusionReason::MissingEffort);
        continue;
      }
      if (*effort < 0.05) {
        addExclusion(batch_index, ExclusionReason::LowEffort);
        continue;
      }
      if (batch_index == kInvalidBatch) continue;

      if (round != nullptr) round->noteEffort(*effort);
      auto& batch = result.batches[batch_index];
      ++batch.valid_events;
      if (ring_valid_seen[ring_id] == 0) {
        ring_valid_seen[ring_id] = 1;
        ++batch.valid_unique_individuals;
      }
      if (round != nullptr) {
        ++round->valid_events;
        ++round->unique_individuals;
      }
    }
  };

  if (!first_is_header) processRow(first_fields);
  while (reader.next(line)) {
    parseDelimitedLine(line, delimiter, fields);
    processRow(fields);
  }
  return result;
}

ArchiveData loadArchive(const std::string& path, char forced_delimiter) {
  ArchiveData archive;
  archive.path = path;
  if (path.empty()) return archive;
  DelimitedReader reader(path);
  std::string line;
  if (!reader.next(line)) return archive;
  const char delimiter =
      forced_delimiter == '\0' ? detectDelimiter(line) : forced_delimiter;
  std::vector<std::string> fields;
  parseDelimitedLine(line, delimiter, fields);

  int batch_column = -1;
  int proportion_column = -1;
  int marked_column = -1;
  int record_column = -1;
  int recaptured_column = -1;
  int round_column = -1;
  bool header = false;
  for (std::size_t i = 0; i < fields.size(); ++i) {
    const auto value = normalizeHeader(fields[i]);
    if (looksLikeBatchHeader(value)) {
      batch_column = static_cast<int>(i);
      header = true;
    }
  }
  if (batch_column < 0) {
    for (std::size_t i = 0; i < fields.size(); ++i) {
      const auto value = normalizeHeader(fields[i]);
      if (containsAny(value, {"proportion", "ratio", "percentage", "proportion",
                              "count", "record", "round", "比例", "记录数",
                              "重捕数", "标记数", "轮次"})) {
        header = true;
        break;
      }
    }
  }
  if (header) {
    for (std::size_t i = 0; i < fields.size(); ++i) {
      const auto value = normalizeHeader(fields[i]);
      if (proportion_column < 0 &&
          containsAny(value, {"proportion", "ratio", "percentage", "已标记比例",
                              "比例", "完整度", "recapturerate"})) {
        proportion_column = static_cast<int>(i);
      }
      if (recaptured_column < 0 && containsAny(value, {"recapturedcount",
                                                       "recapturecount", "重捕数"})) {
        recaptured_column = static_cast<int>(i);
      }
      if (marked_column < 0 &&
          containsAny(value, {"markedcount", "bandedcount", "releasecount", "nmarked",
                              "标记数", "已标记数", "个体数"})) {
        marked_column = static_cast<int>(i);
      }
      if (record_column < 0 &&
          containsAny(value, {"recordcount", "totalcount", "records", "rows",
                              "记录数", "记录计数"})) {
        record_column = static_cast<int>(i);
      }
      if (round_column < 0 && looksLikeRoundIdHeader(value)) {
        round_column = static_cast<int>(i);
      }
    }
    if (batch_column < 0) batch_column = 0;
  } else {
    batch_column = 0;
    proportion_column = 1;
    marked_column = 2;
    record_column = 3;
  }

  std::unordered_map<std::string, std::size_t> entry_index;
  auto ingest = [&](const std::vector<std::string>& row) {
    const std::string batch_id = trimAscii(fieldAt(row, batch_column));
    if (batch_id.empty()) return;
    std::size_t index = 0;
    const auto found = entry_index.find(batch_id);
    if (found == entry_index.end()) {
      index = archive.entries.size();
      entry_index.emplace(batch_id, index);
      archive.entries.emplace_back();
      archive.entries.back().batch_id = batch_id;
    } else {
      index = found->second;
    }
    auto& entry = archive.entries[index];

    const std::string proportion_text = fieldAt(row, proportion_column);
    const auto proportion = parseProportion(proportion_text);
    if (proportion.has_value() && std::isfinite(*proportion)) {
      double value = *proportion;
      if (value >= 0.0 && value <= 1.0) {
        entry.proportion_sum += value;
        ++entry.proportion_count;
      }
    }

    const auto marked = parseEffort(fieldAt(row, marked_column));
    if (marked.has_value() && *marked >= 0.0) {
      entry.marked_count = static_cast<std::uint64_t>(std::llround(*marked));
      entry.has_marked_count = true;
    }
    const auto records = parseEffort(fieldAt(row, record_column));
    if (records.has_value() && *records >= 0.0) {
      entry.record_count = static_cast<std::uint64_t>(std::llround(*records));
      entry.has_record_count = true;
    }
    const auto recaptured = parseEffort(fieldAt(row, recaptured_column));
    if (recaptured.has_value() && *recaptured >= 0.0 && entry.proportion_count == 0) {
      const std::uint64_t denominator =
          entry.has_marked_count ? entry.marked_count : entry.record_count;
      if (denominator > 0) {
        entry.proportion_sum += *recaptured / static_cast<double>(denominator);
        ++entry.proportion_count;
      }
    }
    (void)round_column;
  };

  if (!header) ingest(fields);
  while (reader.next(line)) {
    parseDelimitedLine(line, delimiter, fields);
    ingest(fields);
  }

  for (auto& entry : archive.entries) {
    if (entry.proportion_count > 0) {
      entry.equal_round_proportion =
          entry.proportion_sum / static_cast<double>(entry.proportion_count);
      entry.equal_round_proportion = clamp01(entry.equal_round_proportion);
    }
  }
  return archive;
}

namespace {

bool parseConclusionFlag(const std::string& raw, bool fallback) {
  const std::string value = normalizeHeader(raw);
  if (value.empty()) return fallback;
  if (value == "1" || value == "true" || value == "t" || value == "yes" ||
      value == "y" || value == "different" || value == "difference" ||
      value == "significant" || value == "有差异" || value == "存在差异") {
    return true;
  }
  if (value == "0" || value == "false" || value == "f" || value == "no" ||
      value == "n" || value == "same" || value == "nodifference" ||
      value == "notdifferent" || value == "无差异" || value == "不存在差异" ||
      value == "一致") {
    return false;
  }
  if (containsAny(value, {"nodiff", "notdifferent", "无差异", "不存在差异"})) {
    return false;
  }
  if (containsAny(value, {"different", "significant", "有差异", "存在差异"})) {
    return true;
  }
  return fallback;
}

}  // namespace

ConclusionData loadConclusions(const std::string& path, char forced_delimiter) {
  ConclusionData conclusions;
  conclusions.path = path;
  if (path.empty()) return conclusions;
  DelimitedReader reader(path);
  std::string line;
  if (!reader.next(line)) return conclusions;
  const char delimiter =
      forced_delimiter == '\0' ? detectDelimiter(line) : forced_delimiter;
  std::vector<std::string> fields;
  parseDelimitedLine(line, delimiter, fields);

  int a_column = -1;
  int b_column = -1;
  int flag_column = -1;
  bool header = false;
  for (std::size_t i = 0; i < fields.size(); ++i) {
    const auto value = normalizeHeader(fields[i]);
      if (a_column < 0 && containsAny(value, {"batcha", "batch1", "batchida",
                                            "cohorta", "cohort1", "批次a", "批次1",
                                            "batchx"})) {
      a_column = static_cast<int>(i);
      header = true;
    }
      if (b_column < 0 && containsAny(value, {"batchb", "batch2", "batchidb",
                                            "cohortb", "cohort2", "批次b", "批次2",
                                            "batchy"})) {
      b_column = static_cast<int>(i);
      header = true;
    }
    if (flag_column < 0 && containsAny(value, {"different", "difference", "conclusion",
                                               "significant", "hasdifference", "结论",
                                               "差异", "是否存在"})) {
      flag_column = static_cast<int>(i);
      header = true;
    }
  }
  if (a_column < 0 || b_column < 0) {
    const auto first = normalizeHeader(fields.empty() ? "" : fields[0]);
    const auto second = normalizeHeader(fields.size() > 1 ? fields[1] : "");
    if (looksLikeBatchHeader(first) || looksLikeBatchHeader(second)) {
      header = true;
      a_column = 0;
      b_column = 1;
    } else {
      a_column = 0;
      b_column = 1;
      header = false;
    }
  }
  if (flag_column >= static_cast<int>(fields.size())) flag_column = -1;

  std::set<std::pair<std::string, std::string>> seen;
  auto ingest = [&](const std::vector<std::string>& row) {
    std::string a = trimAscii(fieldAt(row, a_column));
    std::string b = trimAscii(fieldAt(row, b_column));
    if (a.empty() || b.empty() || a == b) return;
    if (b < a) std::swap(a, b);
    bool different = true;
    std::string raw_flag;
    if (flag_column >= 0) {
      raw_flag = fieldAt(row, flag_column);
      different = parseConclusionFlag(raw_flag, true);
    }
    if (!seen.emplace(a, b).second) return;
    ReferenceConclusion conclusion;
    conclusion.batch_a = a;
    conclusion.batch_b = b;
    conclusion.different = different;
    conclusion.raw_conclusion = raw_flag;
    if (different) {
      ++conclusions.explicit_positive;
    } else {
      ++conclusions.explicit_negative;
    }
    conclusions.entries.push_back(std::move(conclusion));
  };

  if (!header) ingest(fields);
  while (reader.next(line)) {
    if (trimAscii(line).empty() || line[0] == '#') continue;
    parseDelimitedLine(line, delimiter, fields);
    ingest(fields);
  }
  return conclusions;
}

}  // namespace gsb
