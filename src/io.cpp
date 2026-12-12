#include "rsdiag/io.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace rsdiag {
namespace {

bool key_in(std::string_view key, std::initializer_list<std::string_view> aliases) {
  for (const auto alias : aliases) {
    if (key == alias) return true;
  }
  return false;
}

std::optional<double> optional_number(const Json& object,
                                      std::initializer_list<std::string_view> keys) {
  for (const auto key : keys) {
    const Json* value = object.find(key);
    if (!value) continue;
    if (value->is_null()) return std::nullopt;
    if (!value->is_number()) {
      throw std::runtime_error("field '" + std::string(key) + "' must be a number or null");
    }
    return value->as_double();
  }
  return std::nullopt;
}

std::optional<std::uint64_t> optional_uint(const Json& object,
                                           std::initializer_list<std::string_view> keys) {
  for (const auto key : keys) {
    const Json* value = object.find(key);
    if (!value) continue;
    if (value->is_null()) return std::nullopt;
    if (!value->is_number() || !std::isfinite(value->as_double()) ||
        value->as_double() < 0.0) {
      throw std::runtime_error("field '" + std::string(key) +
                               "' must be a non-negative integer or null");
    }
    const double number = value->as_double();
    if (std::floor(number) != number) {
      throw std::runtime_error("field '" + std::string(key) + "' must be an integer");
    }
    return static_cast<std::uint64_t>(number);
  }
  return std::nullopt;
}

std::optional<std::int64_t> optional_int(const Json& object,
                                         std::initializer_list<std::string_view> keys) {
  for (const auto key : keys) {
    const Json* value = object.find(key);
    if (!value) continue;
    if (value->is_null()) return std::nullopt;
    if (!value->is_number() || !std::isfinite(value->as_double()) ||
        std::floor(value->as_double()) != value->as_double()) {
      throw std::runtime_error("field '" + std::string(key) + "' must be an integer");
    }
    return static_cast<std::int64_t>(value->as_double());
  }
  return std::nullopt;
}

std::optional<std::string> optional_string(const Json& object,
                                           std::initializer_list<std::string_view> keys) {
  for (const auto key : keys) {
    const Json* value = object.find(key);
    if (!value) continue;
    if (value->is_null()) return std::nullopt;
    if (!value->is_string()) {
      throw std::runtime_error("field '" + std::string(key) + "' must be a string or null");
    }
    return value->as_string();
  }
  return std::nullopt;
}

std::optional<bool> optional_bool(const Json& object,
                                  std::initializer_list<std::string_view> keys) {
  for (const auto key : keys) {
    const Json* value = object.find(key);
    if (!value) continue;
    if (value->is_null()) return std::nullopt;
    if (!value->is_bool()) {
      throw std::runtime_error("field '" + std::string(key) + "' must be a boolean or null");
    }
    return value->as_bool();
  }
  return std::nullopt;
}

std::string required_batch_id(const Json& object) {
  const auto value = optional_string(
      object, {"batch_id", "batchId", "batch", "id", "batch_key", "record_id",
               "batch_code", "批次标识", "批次编号"});
  if (!value || value->empty()) {
    throw std::runtime_error("batch record is missing a non-empty batch_id");
  }
  return *value;
}

bool is_accepted_values_key(std::string_view key) {
  return key_in(key, {"accepted_values", "acceptedValues", "accepted", "samples",
                      "accepted_samples", "accepted_thresholds", "thresholds",
                      "accepted_threshold_values", "values",
                      "接受样本", "接受听阈", "听阈取值"});
}

bool is_wrapper_key(std::string_view key) {
  return key_in(key, {"batches", "records", "entries", "data", "items"});
}

void parse_batch_object(JsonReader& reader, const std::string& source_path,
                        const BatchCallback& callback);

void parse_batch_array(JsonReader& reader, const std::string& source_path,
                       const BatchCallback& callback) {
  reader.expect('[');
  if (reader.peek_nonspace() == ']') {
    reader.get();
    return;
  }
  while (true) {
    if (reader.peek_nonspace() == '{') {
      parse_batch_object(reader, source_path, callback);
    } else {
      throw std::runtime_error("batch array element must be an object");
    }
    const char delimiter = reader.peek_nonspace();
    if (delimiter == ',') {
      reader.get();
      continue;
    }
    if (delimiter == ']') {
      reader.get();
      return;
    }
    throw std::runtime_error("expected ',' or ']' in batch array");
  }
}

void parse_batch_object(JsonReader& reader, const std::string& source_path,
                        const BatchCallback& callback) {
  reader.expect('{');
  BatchRecord batch;
  Json::Object extra;
  bool found_batch_fields = false;

  if (reader.peek_nonspace() == '}') {
    reader.get();
    return;
  }
  while (true) {
    if (reader.peek_nonspace() != '"') {
      throw std::runtime_error("batch object key must be a string");
    }
    const std::string key = reader.read_string();
    reader.expect(':');

    if (is_accepted_values_key(key) && reader.peek_nonspace() == '[') {
      reader.read_number_array(batch.accepted_values);
      found_batch_fields = true;
      const char delimiter = reader.peek_nonspace();
      if (delimiter == ',') {
        reader.get();
        continue;
      }
      if (delimiter == '}') {
        reader.get();
        break;
      }
      throw std::runtime_error("expected ',' or '}' in batch object");
    }
    if (is_wrapper_key(key) && reader.peek_nonspace() == '[') {
      parse_batch_array(reader, source_path, callback);
      const char delimiter = reader.peek_nonspace();
      if (delimiter == ',') {
        reader.get();
        continue;
      }
      if (delimiter == '}') {
        reader.get();
        break;
      }
      throw std::runtime_error("expected ',' or '}' in wrapper object");
    }

    Json value = reader.read_value();
    extra.insert_or_assign(key, std::move(value));
    if (key_in(key, {"batch_id", "batchId", "batch", "id", "批次标识",
                     "批次编号", "subject_group", "group", "group_code", "分组",
                     "requested_samples", "requested", "requests", "请求抽样次数"})) {
      found_batch_fields = true;
    }

    const char delimiter = reader.peek_nonspace();
    if (delimiter == ',') {
      reader.get();
      continue;
    }
    if (delimiter == '}') {
      reader.get();
      break;
    }
    throw std::runtime_error("expected ',' or '}' in batch object");
  }

  if (!found_batch_fields) return;
  const Json fields(std::move(extra));
  batch.batch_id = required_batch_id(fields);
  batch.subject_group = optional_string(
                             fields,
                             {"subject_group", "subjectGroup", "subject_group_code",
                              "subjectGroupCode", "group", "group_id", "group_key",
                              "group_code", "groupCode", "group_name", "被试分组",
                              "被试分组编码", "分组编码", "分组编号"})
                             .value_or("unknown");
  batch.round = optional_int(
                    fields, {"round", "trial_round", "trialRound", "test_round",
                             "round_number", "iteration", "trial", "测试轮次", "轮次"})
                    .value_or(0);
  batch.proposal_scale = optional_number(
                             fields, {"proposal_scale", "proposalScale",
                                      "proposal_scale_level", "scale", "scale_bucket",
                                      "scale_level", "proposal_sd", "proposal_width",
                                      "提议分布尺度档", "尺度档"})
                             .value_or(1.0);
  batch.target_shape = optional_number(
                           fields, {"target_shape", "targetShape", "shape",
                                    "density_shape", "target_shape_parameter",
                                    "density_shape_parameter", "shape_parameter",
                                    "目标密度形状参数", "形状参数"})
                           .value_or(1.0);
  batch.requested_samples = optional_uint(
                                fields, {"requested_samples", "requestedSamples",
                                         "requested", "requests", "num_requests",
                                         "n_requested", "requested_count",
                                         "num_requested", "n_proposals",
                                         "proposal_count", "sample_attempts",
                                         "attempts", "请求抽样次数", "请求次数"})
                                .value_or(0);
  batch.declared_accepted_count = optional_uint(
      fields, {"accepted_count", "acceptedCount", "acceptance_count", "accepted",
               "n_accepted", "accepted_total", "num_accepted", "接受次数"});
  batch.domain_min = optional_number(
      fields, {"domain_min", "domainMin", "threshold_min", "threshold_domain_min",
               "domain_low", "定义域下限"});
  batch.domain_max = optional_number(
      fields, {"domain_max", "domainMax", "threshold_max", "threshold_domain_max",
               "domain_high", "定义域上限"});
  batch.accepted_values_file = optional_string(
      fields, {"accepted_values_file", "acceptedValuesFile", "samples_file",
               "values_file", "accepted_samples_file", "accepted_values_path",
               "accepted_samples_path", "samples_path", "values_path", "接受样本文件"});

  if (batch.batch_id.empty()) {
    throw std::runtime_error("batch_id must not be empty");
  }
  if (!std::isfinite(batch.proposal_scale) || !std::isfinite(batch.target_shape)) {
    throw std::runtime_error("proposal_scale and target_shape must be finite");
  }

  if (batch.accepted_values.empty() && batch.accepted_values_file) {
    std::filesystem::path value_path(*batch.accepted_values_file);
    if (value_path.is_relative()) {
      value_path = std::filesystem::path(source_path).parent_path() / value_path;
    }
    std::ifstream values(value_path);
    if (!values) {
      throw std::runtime_error("cannot open accepted_values_file: " + value_path.string());
    }
    std::string token;
    while (values >> token) {
      std::size_t begin = 0;
      while (begin < token.size()) {
        while (begin < token.size() &&
               (token[begin] == ',' || token[begin] == ';' || token[begin] == '[' ||
                token[begin] == ']')) {
          ++begin;
        }
        std::size_t end = begin;
        while (end < token.size() && token[end] != ',' && token[end] != ';' &&
               token[end] != '[' && token[end] != ']') {
          ++end;
        }
        if (end > begin) {
          const std::string piece = token.substr(begin, end - begin);
          char* parse_end = nullptr;
          errno = 0;
          const double value = std::strtod(piece.c_str(), &parse_end);
          if (errno != 0 || parse_end == piece.c_str() || *parse_end != '\0' ||
              !std::isfinite(value)) {
            throw std::runtime_error("invalid accepted value in " + value_path.string() +
                                     ": " + piece);
          }
          batch.accepted_values.push_back(value);
        }
        begin = end + 1;
      }
    }
  }

  callback(std::move(batch));
}

std::vector<Json> read_json_values(const std::string& path) {
  std::ifstream input(path);
  if (!input) throw std::runtime_error("cannot open JSON file: " + path);
  JsonReader reader(input, path);
  std::vector<Json> values;
  while (!reader.at_end()) {
    Json value = reader.read_value();
    if (value.is_array()) {
      for (auto& element : value.array()) values.push_back(std::move(element));
    } else {
      values.push_back(std::move(value));
    }
  }
  return values;
}

LedgerEntry ledger_from_json(const Json& value,
                             const std::string& key_hint = {}) {
  if (!value.is_object()) throw std::runtime_error("ledger entry must be an object");
  LedgerEntry entry;
  entry.present = true;
  const auto batch_id = optional_string(
      value, {"batch_id", "batchId", "batch", "id", "batch_key", "record_id",
              "batch_code", "批次标识", "批次编号"});
  entry.batch_id = batch_id.value_or(key_hint);
  entry.subject_group = optional_string(
                            value, {"subject_group", "subjectGroup", "subject_group_code",
                                    "subjectGroupCode", "group", "group_id",
                                    "group_key", "group_code", "groupCode",
                                    "group_name", "被试分组", "被试分组编码", "分组编号"})
                            .value_or("");
  entry.round = optional_int(value, {"round", "trial_round", "test_round",
                                     "round_number", "iteration", "trial",
                                     "测试轮次", "轮次"});
  entry.accepted_count = optional_uint(
      value, {"accepted_count", "acceptedCount", "acceptance_count", "accepted",
              "n_accepted", "accepted_total", "num_accepted", "接受次数"});
  entry.acceptance_rate = optional_number(
      value, {"acceptance_rate", "acceptanceRate", "accept_rate", "sampling_rate",
              "rate", "接受率"});
  entry.center = optional_number(
      value, {"center", "centre", "central_value", "central_estimate", "median",
              "mean", "中心量"});
  entry.interval_low = optional_number(
      value, {"interval_low", "intervalLow", "lower", "lower_bound", "ci_low",
              "ciLower", "ci_lower", "lo", "interval_start", "区间下限", "区间下端点"});
  entry.interval_high = optional_number(
      value, {"interval_high", "intervalHigh", "upper", "upper_bound", "ci_high",
              "ciUpper", "ci_upper", "hi", "interval_end", "区间上限", "区间上端点"});
  entry.effective_n = optional_uint(
      value, {"effective_n", "effectiveN", "effective_sample_size",
              "effectiveSampleSize", "effective_samples", "n_eff", "n_effective",
              "ess", "有效样本量"});
  entry.citable = optional_bool(
      value, {"citable", "is_citable", "citation_eligible", "eligible",
              "referenceable", "可引用"});
  entry.reason_category = optional_string(
      value, {"reason_category", "reasonCategory", "reason_code", "reason", "category",
              "non_citable_reason", "noncitation_reason", "原因类别", "原因"});
  entry.special_case = optional_string(
      value, {"special_case", "specialCase", "special_conclusion", "boundary_case",
              "专门结论"});
  entry.group_center = optional_number(value, {"group_center", "groupCenter"});
  entry.overall_center = optional_number(value, {"overall_center", "overallCenter"});
  if (entry.batch_id.empty()) {
    throw std::runtime_error("ledger entry is missing batch_id");
  }
  return entry;
}

}  // namespace

Policy load_policy_file(const std::string& path) {
  Policy policy;
  if (path.empty()) return policy;
  const auto values = read_json_values(path);
  if (values.empty()) return policy;
  const Json* object = &values.front();
  if (!object->is_object()) throw std::runtime_error("policy file must contain an object");
  if (const Json* nested = object->find_any({"policy", "config"}); nested && nested->is_object()) {
    object = nested;
  }
  if (const Json* value = object->find_any(
          {"domain_min", "domainMin", "threshold_min", "定义域下限"})) {
    policy.domain_min = value->as_double(policy.domain_min);
  }
  if (const Json* value = object->find_any(
          {"domain_max", "domainMax", "threshold_max", "定义域上限"})) {
    policy.domain_max = value->as_double(policy.domain_max);
  }
  if (const Json* domain = object->find("domain"); domain && domain->is_object()) {
    if (const Json* value = domain->find("min")) policy.domain_min = value->as_double();
    if (const Json* value = domain->find("max")) policy.domain_max = value->as_double();
  }
  if (const Json* value = object->find_any(
          {"confidence_level", "confidenceLevel", "confidence", "置信水平"})) {
    policy.confidence_level = value->as_double(policy.confidence_level);
  }
  if (const Json* value = object->find_any(
          {"min_citable_effective_n", "minCitableEffectiveN", "min_n", "minimum_n",
           "min_samples", "可引用最小有效样本量"})) {
    policy.min_citable_effective_n = value->as_size(policy.min_citable_effective_n);
  }
  if (const Json* value = object->find_any(
          {"degenerate_absolute_tolerance", "degenerateAbsoluteTolerance",
           "degenerate_abs_tol"})) {
    policy.degenerate_absolute_tolerance = value->as_double();
  }
  if (const Json* value = object->find_any(
          {"degenerate_relative_tolerance", "degenerateRelativeTolerance",
           "degenerate_rel_tol"})) {
    policy.degenerate_relative_tolerance = value->as_double();
  }
  if (const Json* value = object->find_any(
          {"low_acceptance_rate_warning", "lowAcceptanceRateWarning"})) {
    policy.low_acceptance_rate_warning = value->as_double();
  }
  if (const Json* value = object->find_any(
          {"clamp_interval_to_domain", "clampIntervalToDomain"})) {
    policy.clamp_interval_to_domain = value->as_bool();
  }
  if (const Json* value = object->find_any(
          {"relative_tolerance", "relativeTolerance", "center_tolerance"})) {
    policy.relative_tolerance = value->as_double();
  }
  if (const Json* value = object->find_any(
          {"rate_relative_tolerance", "rateRelativeTolerance"})) {
    policy.rate_relative_tolerance = value->as_double();
  }
  return policy;
}

void stream_batches_file(const std::string& path, const BatchCallback& callback) {
  std::ifstream input(path);
  if (!input) throw std::runtime_error("cannot open batch file: " + path);
  JsonReader reader(input, path);
  if (reader.at_end()) return;

  if (reader.peek_nonspace() == '[') {
    parse_batch_array(reader, path, callback);
    return;
  }

  while (!reader.at_end()) {
    if (reader.peek_nonspace() == ',') {
      reader.get();
      continue;
    }
    if (reader.peek_nonspace() != '{') {
      throw std::runtime_error("top-level batch records must be JSON objects");
    }
    parse_batch_object(reader, path, callback);
  }
}

std::vector<BatchRecord> load_batches_file(const std::string& path) {
  std::vector<BatchRecord> batches;
  stream_batches_file(path, [&batches](BatchRecord&& batch) {
    batches.push_back(std::move(batch));
  });
  return batches;
}

std::vector<LedgerEntry> load_ledger_file(const std::string& path) {
  std::vector<LedgerEntry> entries;
  for (const auto& value : read_json_values(path)) {
    if (!value.is_object()) continue;
    const Json* nested = nullptr;
    for (const auto key : {"ledger", "entries", "batches", "records"}) {
      nested = value.find(key);
      if (nested && nested->is_array()) break;
      nested = nullptr;
    }
    if (nested) {
      for (const auto& element : nested->array()) {
        entries.push_back(ledger_from_json(element));
      }
      continue;
    }
    if (value.contains("batch_id") || value.contains("batchId") ||
        value.contains("id")) {
      entries.push_back(ledger_from_json(value));
      continue;
    }
    // Also support a mapping of batch_id -> record.
    bool found_named_entry = false;
    for (const auto& [key, element] : value.object()) {
      if (!element.is_object()) continue;
      entries.push_back(ledger_from_json(element, key));
      found_named_entry = true;
    }
    if (!found_named_entry) {
      throw std::runtime_error("unrecognised ledger document shape in " + path);
    }
  }
  return entries;
}

void write_text_file(const std::string& path, const std::string& contents) {
  std::ofstream output(path, std::ios::binary);
  if (!output) throw std::runtime_error("cannot open output file: " + path);
  output << contents;
  if (!output) throw std::runtime_error("failed while writing output file: " + path);
}

std::string read_text_file(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw std::runtime_error("cannot open input file: " + path);
  std::string contents((std::istreambuf_iterator<char>(input)),
                       std::istreambuf_iterator<char>());
  return contents;
}

}  // namespace rsdiag
