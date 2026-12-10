#include "bridge/config.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <sstream>
#include <string_view>

#include "bridge/error.hpp"
#include "bridge/json.hpp"
#include "bridge/text.hpp"

namespace bridge {
namespace {

const JsonValue* find_anywhere(const JsonValue& root,
                               std::initializer_list<std::string_view> keys) {
  if (const JsonValue* value = root.find_any(keys)) {
    return value;
  }
  for (const std::string_view container : {"scope", "limits", "business",
                                           "resource_limits"}) {
    if (const JsonValue* nested = root.find(container)) {
      if (const JsonValue* value = nested->find_any(keys)) {
        return value;
      }
    }
  }
  return nullptr;
}

bool json_size_range(const JsonValue* value, SizeRange& range) {
  if (value == nullptr || value->is_null()) {
    return false;
  }
  if (value->is_number()) {
    const double number = value->as_number();
    if (!(number >= 0.0) || number != static_cast<double>(static_cast<std::uint64_t>(number))) {
      throw AppError(ErrorCode::Parse, "size range bound must be a nonnegative integer");
    }
    range.enabled = true;
    range.min = static_cast<std::uint64_t>(number);
    range.max = range.min;
    return true;
  }
  if (value->is_array()) {
    const auto& array = value->as_array();
    if (array.size() != 2 || !array[0].is_number() || !array[1].is_number()) {
      throw AppError(ErrorCode::Parse, "size range must be [min,max]");
    }
    const double low = array[0].as_number();
    const double high = array[1].as_number();
    if (low < 0.0 || high < low) {
      throw AppError(ErrorCode::Parse, "invalid size range [min,max]");
    }
    range.enabled = true;
    range.min = static_cast<std::uint64_t>(low);
    range.max = static_cast<std::uint64_t>(high);
    return true;
  }
  if (value->is_object()) {
    const JsonValue* low = value->find_any({"min", "minimum", "lo"});
    const JsonValue* high = value->find_any({"max", "maximum", "hi"});
    if (low == nullptr || high == nullptr || !low->is_number() || !high->is_number()) {
      throw AppError(ErrorCode::Parse, "size range object must contain min and max");
    }
    const double low_value = low->as_number();
    const double high_value = high->as_number();
    if (low_value < 0.0 || high_value < low_value) {
      throw AppError(ErrorCode::Parse, "invalid size range min/max");
    }
    range.enabled = true;
    range.min = static_cast<std::uint64_t>(low_value);
    range.max = static_cast<std::uint64_t>(high_value);
    return true;
  }
  throw AppError(ErrorCode::Parse, "size range must be a number or [min,max]");
}

double json_number_or(const JsonValue* value, double fallback) {
  return value != nullptr && value->is_number() ? value->as_number() : fallback;
}

std::map<std::string, std::string> read_key_values(const std::string& path) {
  std::ifstream input(path);
  if (!input) {
    throw AppError(ErrorCode::Io, "cannot open config file: " + path);
  }
  std::map<std::string, std::string> values;
  std::string line;
  while (std::getline(input, line)) {
    std::string_view view = trim_view(line);
    if (view.empty() || view.front() == '#') {
      continue;
    }
    std::size_t split = view.find('=');
    if (split == std::string_view::npos) {
      split = view.find(':');
    }
    if (split == std::string_view::npos) {
      split = view.find(',');
    }
    if (split == std::string_view::npos) {
      continue;
    }
    std::string key = normalize_name(view.substr(0, split));
    std::string value = trim_copy(view.substr(split + 1));
    values[std::move(key)] = std::move(value);
  }
  return values;
}

bool parse_range_text(const std::string& text, SizeRange& range) {
  std::string cleaned = text;
  std::replace(cleaned.begin(), cleaned.end(), ':', ',');
  std::replace(cleaned.begin(), cleaned.end(), '-', ',');
  std::vector<std::string> parts;
  std::stringstream stream(cleaned);
  std::string part;
  while (std::getline(stream, part, ',')) {
    parts.push_back(trim_copy(part));
  }
  if (parts.size() != 2) {
    return false;
  }
  std::uint64_t low = 0;
  std::uint64_t high = 0;
  if (!parse_uint64(parts[0], low) || !parse_uint64(parts[1], high) ||
      high < low) {
    return false;
  }
  range.enabled = true;
  range.min = low;
  range.max = high;
  return true;
}

std::string describe_range(const SizeRange& range) {
  return "[" + std::to_string(range.min) + "," + std::to_string(range.max) + "]";
}

void check_axis(const char* name, std::size_t actual, const SizeRange& range) {
  if (!range.enabled) {
    return;
  }
  if (actual < range.min || actual > range.max) {
    throw AppError(ErrorCode::Scope,
                   std::string("E_SCOPE axis=") + name + " value=" +
                       std::to_string(actual) + " allowed=" +
                       describe_range(range));
  }
}

}  // namespace

ScopeConfig ScopeConfig::defaults() {
  ScopeConfig config;
  config.temperature_nodes = {true, 16, 64};
  config.traffic_nodes = {true, 12, 48};
  config.age_nodes = {true, 8, 32};
  config.batch_points = {true, 50000, 500000};
  config.batch_count = {true, 8, 20};
  return config;
}

ScopeConfig ScopeConfig::load(const std::string& path) {
  ScopeConfig config;
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw AppError(ErrorCode::Io, "cannot open config file: " + path);
  }
  std::ostringstream text;
  text << input.rdbuf();
  const std::string contents = text.str();
  std::string_view first = trim_view(contents);
  if (first.empty()) {
    throw AppError(ErrorCode::Parse, "config file is empty: " + path);
  }

  if (first.front() == '{') {
    const JsonValue root = JsonValue::parse(contents, path);
    json_size_range(find_anywhere(root, {"temperature_nodes", "temperature_axis",
                                         "temperature", "temp_nodes"}),
                    config.temperature_nodes);
    json_size_range(find_anywhere(root, {"traffic_nodes", "traffic_axis",
                                         "traffic", "flow_nodes", "traffic_flow_nodes"}),
                    config.traffic_nodes);
    json_size_range(find_anywhere(root, {"age_nodes", "age_axis", "age",
                                         "structure_age_nodes"}),
                    config.age_nodes);
    json_size_range(find_anywhere(root, {"batch_points", "points_per_batch",
                                         "batch_size", "points"}),
                    config.batch_points);
    json_size_range(find_anywhere(root, {"batch_count", "batches", "num_batches",
                                         "batch_number"}),
                    config.batch_count);

    config.overlimit_cap = static_cast<std::size_t>(std::max(
        0.0, json_number_or(find_anywhere(root, {"overlimit_cap", "max_overlimits",
                                                 "error_list_cap"}),
                            static_cast<double>(config.overlimit_cap))));
    config.worker_threads = static_cast<std::size_t>(std::max(
        0.0, json_number_or(find_anywhere(root, {"worker_threads", "threads",
                                                 "io_threads"}),
                            static_cast<double>(config.worker_threads))));
    config.error_policy.tight = json_number_or(
        find_anywhere(root, {"tight_tolerance", "tight_error", "error_1e6"}),
        config.error_policy.tight);
    config.error_policy.loose = json_number_or(
        find_anywhere(root, {"loose_tolerance", "loose_error", "error_1e3"}),
        config.error_policy.loose);
    config.error_policy.tight_ratio = json_number_or(
        find_anywhere(root, {"tight_ratio", "within_tight_ratio", "min_tight_ratio"}),
        config.error_policy.tight_ratio);
    config.p95_limit_ms = json_number_or(
        find_anywhere(root, {"p95_limit_ms", "batch_p95_ms", "p95_ms"}),
        config.p95_limit_ms);
    config.max_batch_factor = json_number_or(
        find_anywhere(root, {"max_batch_factor", "slowest_batch_factor"}),
        config.max_batch_factor);
    config.rss_tier_a_mib = json_number_or(
        find_anywhere(root, {"rss_tier_a_mib", "rss_limit_mib", "memory_limit_mib"}),
        config.rss_tier_a_mib);
    config.rss_tier_b_mib = json_number_or(
        find_anywhere(root, {"rss_tier_b_mib", "relaxed_rss_limit_mib"}),
        config.rss_tier_b_mib);
    config.max_increment_mib = json_number_or(
        find_anywhere(root, {"max_increment_mib", "working_increment_limit_mib",
                             "rss_increment_limit_mib",
                             "memory_increment_limit_mib"}),
        config.max_increment_mib);
  } else {
    const auto values = read_key_values(path);
    const auto range_value = [&](std::initializer_list<std::string_view> keys,
                                 SizeRange& range) {
      for (const std::string_view key : keys) {
        const auto it = values.find(normalize_name(key));
        if (it != values.end()) {
          parse_range_text(it->second, range);
          return;
        }
      }
    };
    range_value({"temperature_nodes", "temperature_axis"}, config.temperature_nodes);
    range_value({"traffic_nodes", "traffic_axis"}, config.traffic_nodes);
    range_value({"age_nodes", "age_axis"}, config.age_nodes);
    range_value({"batch_points", "points_per_batch", "batch_size"},
                config.batch_points);
    range_value({"batch_count", "num_batches"}, config.batch_count);
    const auto thread_it = values.find("threads");
    if (thread_it != values.end()) {
      std::uint64_t threads = 0;
      if (parse_uint64(thread_it->second, threads)) {
        config.worker_threads = static_cast<std::size_t>(threads);
      }
    }
    const auto increment_it = values.find("max_increment_mib");
    if (increment_it != values.end()) {
      double increment = 0.0;
      if (parse_double(increment_it->second, increment)) {
        config.max_increment_mib = increment;
      }
    }
  }

  if (config.error_policy.tight < 0.0 || config.error_policy.loose < 0.0 ||
      config.error_policy.tight > config.error_policy.loose ||
      config.error_policy.tight_ratio < 0.0 ||
      config.error_policy.tight_ratio > 1.0 || config.p95_limit_ms <= 0.0 ||
      config.max_batch_factor <= 0.0 || config.rss_tier_a_mib <= 0.0 ||
      config.rss_tier_b_mib <= 0.0 || config.max_increment_mib < 0.0) {
    throw AppError(ErrorCode::Parse,
                   "invalid tolerance or resource limit configuration");
  }
  return config;
}

void ScopeConfig::validate_grid(const Grid& grid) const {
  check_axis("temperature", grid.axes()[0].size(), temperature_nodes);
  check_axis("traffic", grid.axes()[1].size(), traffic_nodes);
  check_axis("age", grid.axes()[2].size(), age_nodes);
}

void ScopeConfig::validate_batches(const TableSpec& query) const {
  if (batch_count.enabled &&
      (query.batch_count() < batch_count.min || query.batch_count() > batch_count.max)) {
    throw AppError(ErrorCode::Scope,
                   "E_SCOPE axis=batch_count value=" +
                       std::to_string(query.batch_count()) + " allowed=" +
                       describe_range(batch_count));
  }
  if (!batch_points.enabled) {
    return;
  }
  for (const BatchLocation& batch : query.batches()) {
    if (batch.point_count < batch_points.min ||
        batch.point_count > batch_points.max) {
      throw AppError(ErrorCode::Scope,
                     "E_SCOPE axis=batch_points batch=" + batch.batch_id +
                         " value=" + std::to_string(batch.point_count) +
                         " allowed=" + describe_range(batch_points));
    }
  }
}

bool ScopeConfig::enforce_scope() const noexcept {
  return temperature_nodes.enabled || traffic_nodes.enabled || age_nodes.enabled ||
         batch_points.enabled || batch_count.enabled;
}

}  // namespace bridge
