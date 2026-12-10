#include "bridge/engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "bridge/batch_loader.hpp"
#include "bridge/error.hpp"
#include "bridge/fast_io.hpp"
#include "bridge/resource.hpp"
#include "bridge/text.hpp"

namespace bridge {
namespace {

using Clock = std::chrono::steady_clock;

constexpr double kMiB = 1024.0 * 1024.0;

struct BatchStatsJson {
  std::uint64_t batch_index = 0;
  std::string batch_id;
  BatchErrorReport report;
  double elapsed_ms = 0.0;
};

std::string batch_ordinal_key(std::string_view id) {
  const std::string lower = lower_ascii(id);
  std::size_t begin = lower.size();
  while (begin > 0 && lower[begin - 1] >= '0' && lower[begin - 1] <= '9') {
    --begin;
  }
  if (begin == lower.size()) {
    return lower;
  }
  std::string digits = lower.substr(begin);
  const std::size_t first_nonzero = digits.find_first_not_of('0');
  if (first_nonzero == std::string::npos) {
    return "0";
  }
  return digits.substr(first_nonzero);
}

std::vector<int> map_reference_batches(const TableSpec& query,
                                       const TableSpec& reference) {
  std::vector<int> mapping(query.batch_count(), -1);
  std::unordered_map<std::string, int> exact;
  std::unordered_map<std::string, int> suffix;
  std::unordered_set<std::string> duplicate_suffix;
  for (std::size_t i = 0; i < reference.batches().size(); ++i) {
    exact.emplace(reference.batches()[i].batch_id, static_cast<int>(i));
    const std::string key = batch_ordinal_key(reference.batches()[i].batch_id);
    if (suffix.find(key) == suffix.end()) {
      suffix.emplace(key, static_cast<int>(i));
    } else {
      duplicate_suffix.insert(key);
    }
  }

  bool ordinal_fallback = reference.batch_count() == query.batch_count();
  for (std::size_t i = 0; i < query.batch_count(); ++i) {
    const BatchLocation& query_batch = query.batches()[i];
    const auto exact_it = exact.find(query_batch.batch_id);
    if (exact_it != exact.end() &&
        reference.batches()[static_cast<std::size_t>(exact_it->second)]
                .point_count == query_batch.point_count) {
      mapping[i] = exact_it->second;
      continue;
    }
    const std::string key = batch_ordinal_key(query_batch.batch_id);
    const auto suffix_it = suffix.find(key);
    if (suffix_it != suffix.end() && duplicate_suffix.count(key) == 0 &&
        reference.batches()[static_cast<std::size_t>(suffix_it->second)]
                .point_count == query_batch.point_count) {
      mapping[i] = suffix_it->second;
      continue;
    }
    if (ordinal_fallback &&
        reference.batches()[i].point_count == query_batch.point_count) {
      mapping[i] = static_cast<int>(i);
      continue;
    }
    throw AppError(ErrorCode::Reference,
                   "no reference batch matches query batch " +
                       query_batch.batch_id + " (points=" +
                       std::to_string(query_batch.point_count) + ")");
  }
  return mapping;
}

void put_json_string(OutputBuffer& out, std::string_view value) {
  out.put_char('"');
  for (const unsigned char c : value) {
    switch (c) {
      case '"':
        out.put("\\\"");
        break;
      case '\\':
        out.put("\\\\");
        break;
      case '\b':
        out.put("\\b");
        break;
      case '\f':
        out.put("\\f");
        break;
      case '\n':
        out.put("\\n");
        break;
      case '\r':
        out.put("\\r");
        break;
      case '\t':
        out.put("\\t");
        break;
      default:
        if (c < 0x20U) {
          char escaped[7];
          std::snprintf(escaped, sizeof(escaped), "\\u%04x",
                        static_cast<unsigned>(c));
          out.put(escaped);
        } else {
          out.put_char(static_cast<char>(c));
        }
        break;
    }
  }
  out.put_char('"');
}

void put_json_double(OutputBuffer& out, double value) {
  if (!std::isfinite(value)) {
    out.put("null");
    return;
  }
  out.put_double(value, 17);
}

double percentile95_ms(std::vector<double> values) {
  if (values.empty()) {
    return 0.0;
  }
  std::sort(values.begin(), values.end());
  const std::size_t rank = static_cast<std::size_t>(
      std::ceil(0.95 * static_cast<double>(values.size())));
  const std::size_t index = rank == 0 ? 0 : rank - 1;
  return values[std::min(index, values.size() - 1)];
}

void write_batch_summary_row(OutputBuffer& out, std::uint64_t batch_index,
                             const BatchRunResult& batch) {
  const BatchErrorReport& report = batch.report;
  out.put_uint(batch_index);
  out.put_char(',');
  out.put_csv_string(batch.batch_id);
  out.put_char(',');
  out.put_uint(report.points);
  out.put_char(',');
  out.put_uint(report.ok_points);
  out.put_char(',');
  out.put_uint(report.out_of_range_points);
  out.put_char(',');
  out.put_uint(report.invalid_input_points + report.non_finite_points);
  out.put_char(',');
  out.put_uint(report.compared_points);
  out.put_char(',');
  out.put_uint(report.within_tight);
  out.put_char(',');
  out.put_uint(report.within_loose);
  out.put_char(',');
  out.put_uint(report.overlimit_total);
  out.put_char(',');
  out.put_uint(report.overlimits.size());
  out.put_char(',');
  out.put_uint(report.overlimit_dropped);
  out.put_char(',');
  out.put_double(report.tight_ratio(), 9);
  out.put_char(',');
  out.put_double(report.loose_ratio(), 9);
  out.put_char(',');
  out.put_double(report.max_abs_error, 17);
  out.put_char(',');
  out.put_double(report.mean_abs_error, 17);
  out.put_char(',');
  out.put_double(batch.elapsed_ms, 9);
  out.put_char('\n');
}

void write_overlimits(OutputBuffer& out, std::uint64_t batch_index,
                      const BatchErrorReport& report) {
  for (const OverlimitRecord& record : report.overlimits) {
    out.put_uint(batch_index);
    out.put_char(',');
    out.put_csv_string(record.batch_id);
    out.put_char(',');
    out.put_uint(record.point_index);
    out.put_char(',');
    out.put_double(record.temperature, 17);
    out.put_char(',');
    out.put_double(record.traffic, 17);
    out.put_char(',');
    out.put_double(record.age, 17);
    out.put_char(',');
    out.put_double(record.coefficient, 17);
    out.put_char(',');
    out.put_double(record.reference, 17);
    out.put_char(',');
    out.put_double(record.abs_error, 17);
    out.put_char(',');
    out.put(record.status);
    out.put_char('\n');
  }
}

std::string csv_escape(std::string_view value) {
  bool quote = false;
  for (const char c : value) {
    if (c == ',' || c == '"' || c == '\n' || c == '\r') {
      quote = true;
      break;
    }
  }
  if (!quote) {
    return std::string(value);
  }
  std::string escaped;
  escaped.reserve(value.size() + 2);
  escaped.push_back('"');
  for (const char c : value) {
    if (c == '"') {
      escaped.push_back('"');
    }
    escaped.push_back(c);
  }
  escaped.push_back('"');
  return escaped;
}

void append_uint(std::string& out, std::uint64_t value) {
  char buffer[32];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  out.append(buffer, static_cast<std::size_t>(result.ptr - buffer));
}

void append_double(std::string& out, double value, int precision = 0) {
  if (!std::isfinite(value)) {
    return;
  }
  char buffer[64];
  const auto result =
      precision > 0
          ? std::to_chars(buffer, buffer + sizeof(buffer), value,
                          std::chars_format::general, precision)
          : std::to_chars(buffer, buffer + sizeof(buffer), value);
  if (result.ec == std::errc{}) {
    out.append(buffer, static_cast<std::size_t>(result.ptr - buffer));
  }
}

struct ChunkOutput {
  BatchErrorReport report;
  std::string rows;
};

void process_chunk(const ParsedQueryPoint* query,
                   const ParsedReferencePoint* reference,
                   bool external_reference, bool compare_point_ids,
                   std::size_t begin, std::size_t end, const Grid& grid,
                   const ScopeConfig& config, std::uint64_t batch_index,
                   const std::string& batch_id, const std::string& row_prefix,
                   ChunkOutput& output) {
  BatchAccumulator accumulator(config.error_policy, config.overlimit_cap);
  output.rows.reserve((end - begin) *
                      (row_prefix.size() + 48U));
  for (std::size_t i = begin; i < end; ++i) {
    const ParsedQueryPoint& point = query[i];
    bool has_reference = false;
    double expected = std::numeric_limits<double>::quiet_NaN();
    if (external_reference) {
      if (compare_point_ids && point.point_id != reference[i].point_id) {
        throw AppError(ErrorCode::Reference,
                       "point index mismatch in batch " + batch_id +
                           ": query=" + std::to_string(point.point_id) +
                           " reference=" +
                           std::to_string(reference[i].point_id));
      }
      expected = reference[i].expected;
      has_reference = std::isfinite(expected);
    } else {
      expected = point.expected;
      has_reference = std::isfinite(expected);
    }

    const GridEvalResult result = grid.evaluate(
        point.temperature, point.traffic, point.age);
    if (result.status == EvalStatus::Ok) {
      accumulator.add_success(has_reference, expected, result.coefficient,
                              point.temperature, point.traffic, point.age,
                              point.point_id);
    } else {
      accumulator.add_non_ok(point.temperature, point.traffic, point.age,
                             point.point_id,
                             eval_status_name(result.status));
    }

    output.rows.append(row_prefix);
    append_uint(output.rows, point.point_id);
    output.rows.push_back(',');
    if (result.status == EvalStatus::Ok) {
      append_double(output.rows, result.coefficient);
    }
    output.rows.push_back(',');
    output.rows.append(eval_status_name(result.status));
    output.rows.push_back('\n');
  }
  output.report = accumulator.finish(batch_index, batch_id);
}

void write_summary_json(const EngineOptions& options, RunResult& run,
                        const std::string& path) {
  OutputBuffer out(path, 1U << 18U);
  out.put("{\n  \"status\": ");
  put_json_string(out, run.pass ? "PASS" : "FAIL");
  out.put(",\n  \"checks\": {\n    \"accuracy\": {\"evaluated\": ");
  out.put(run.reference_evaluated ? "true" : "false");
  out.put(", \"pass\": ");
  out.put(run.accuracy_pass ? "true" : "false");
  out.put("},\n    \"boundary\": {\"pass\": ");
  out.put(run.boundary_pass ? "true" : "false");
  out.put("},\n    \"latency\": {\"pass\": ");
  out.put(run.latency_pass ? "true" : "false");
  out.put("},\n    \"working_increment\": {\"pass\": ");
  out.put(run.working_increment_pass ? "true" : "false");
  out.put("},\n    \"resource_combination\": {\"pass\": ");
  out.put(run.resource_pass ? "true" : "false");
  out.put("}\n  },\n  \"batch_count\": ");
  out.put_uint(run.batches.size());
  out.put(",\n  \"total_points\": ");
  out.put_uint(run.total_points);
  out.put(",\n  \"total_compared\": ");
  out.put_uint(run.total_compared);
  out.put(",\n  \"reference_evaluated\": ");
  out.put(run.reference_evaluated ? "true" : "false");
  out.put(",\n  \"accuracy\": {\n    \"tight_threshold\": ");
  put_json_double(out, options.config.error_policy.tight);
  out.put(",\n    \"loose_threshold\": ");
  put_json_double(out, options.config.error_policy.loose);
  out.put(",\n    \"tight_ratio_min\": ");
  put_json_double(out, options.config.error_policy.tight_ratio);
  out.put(",\n    \"tight_ratio\": ");
  put_json_double(out, run.total_compared == 0
                           ? 0.0
                           : static_cast<double>(run.total_within_tight) /
                                 static_cast<double>(run.total_compared));
  out.put(",\n    \"loose_ratio\": ");
  put_json_double(out, run.total_compared == 0
                           ? 0.0
                           : static_cast<double>(run.total_within_loose) /
                                 static_cast<double>(run.total_compared));
  out.put(",\n    \"pass\": ");
  out.put(run.accuracy_pass ? "true" : "false");
  out.put("\n  },\n  \"resources\": {\n    \"peak_rss_mib\": ");
  put_json_double(out, run.peak_rss_mib);
  out.put(",\n    \"current_rss_mib\": ");
  put_json_double(out, run.current_rss_mib);
  out.put(",\n    \"input_baseline_mib\": ");
  put_json_double(out, run.input_baseline_mib);
  out.put(",\n    \"working_increment_mib\": ");
  put_json_double(out, run.working_increment_mib);
  out.put(",\n    \"working_increment_limit_mib\": ");
  put_json_double(out, options.config.max_increment_mib);
  out.put(",\n    \"working_increment_pass\": ");
  out.put(run.working_increment_pass ? "true" : "false");
  out.put(",\n    \"tier_a_peak_rss_limit_mib\": ");
  put_json_double(out, options.config.rss_tier_a_mib);
  out.put(",\n    \"tier_b_peak_rss_limit_mib\": ");
  put_json_double(out, options.config.rss_tier_b_mib);
  out.put(",\n    \"p95_ms\": ");
  put_json_double(out, run.p95_ms);
  out.put(",\n    \"max_batch_ms\": ");
  put_json_double(out, run.max_batch_ms);
  out.put(",\n    \"slowest_over_p95\": ");
  put_json_double(out, run.slowest_over_p95);
  out.put(",\n    \"latency_pass\": ");
  out.put(run.latency_pass ? "true" : "false");
  out.put(",\n    \"tier_a_pass\": ");
  out.put(run.tier_a_pass ? "true" : "false");
  out.put(",\n    \"tier_b_pass\": ");
  out.put(run.tier_b_pass ? "true" : "false");
  out.put(",\n    \"resource_combination_pass\": ");
  out.put(run.resource_pass ? "true" : "false");
  out.put("\n  },\n  \"boundary\": {\n    \"out_of_range_points\": ");
  out.put_uint(run.total_out_of_range);
  out.put(",\n    \"invalid_input_points\": ");
  out.put_uint(run.total_invalid_input);
  out.put(",\n    \"non_finite_points\": ");
  out.put_uint(run.total_non_finite);
  out.put(",\n    \"reference_missing_points\": ");
  out.put_uint(run.total_reference_missing);
  out.put(",\n    \"pass\": ");
  out.put(run.boundary_pass ? "true" : "false");
  out.put("\n  },\n  \"batches\": [\n");
  for (std::size_t i = 0; i < run.batches.size(); ++i) {
    const BatchRunResult& batch = run.batches[i];
    const BatchErrorReport& report = batch.report;
    out.put("    {\"batch_index\": ");
    out.put_uint(i + 1);
    out.put(", \"batch_id\": ");
    put_json_string(out, batch.batch_id);
    out.put(", \"points\": ");
    out.put_uint(report.points);
    out.put(", \"ok_points\": ");
    out.put_uint(report.ok_points);
    out.put(", \"out_of_range_points\": ");
    out.put_uint(report.out_of_range_points);
    out.put(", \"invalid_input_points\": ");
    out.put_uint(report.invalid_input_points);
    out.put(", \"non_finite_points\": ");
    out.put_uint(report.non_finite_points);
    out.put(", \"reference_missing_points\": ");
    out.put_uint(report.reference_missing_points);
    out.put(", \"compared_points\": ");
    out.put_uint(report.compared_points);
    out.put(", \"within_1e_6\": ");
    out.put_uint(report.within_tight);
    out.put(", \"within_1e_3\": ");
    out.put_uint(report.within_loose);
    out.put(", \"overlimit_total\": ");
    out.put_uint(report.overlimit_total);
    out.put(", \"overlimit_listed\": ");
    out.put_uint(report.overlimits.size());
    out.put(", \"max_abs_error\": ");
    put_json_double(out, report.max_abs_error);
    out.put(", \"mean_abs_error\": ");
    put_json_double(out, report.mean_abs_error);
    out.put(", \"elapsed_ms\": ");
    put_json_double(out, batch.elapsed_ms);
    out.put_char('}');
    if (i + 1 != run.batches.size()) {
      out.put_char(',');
    }
    out.put_char('\n');
  }
  out.put("  ]\n}\n");
  out.flush();
}

}  // namespace

RunResult run_engine(const EngineOptions& options) {
  if (options.grid == nullptr || options.queries == nullptr) {
    throw AppError(ErrorCode::Internal, "engine requires grid and query tables");
  }
  if (options.write_outputs && options.output_dir.empty()) {
    throw AppError(ErrorCode::Usage, "output directory is required");
  }

  RunResult run;
  run.reference_evaluated = options.references != nullptr ||
                            options.queries->has_expected_column();
  run.peak_rss_bytes = read_memory_snapshot().peak_bytes;

  std::unique_ptr<OutputBuffer> coefficients_out;
  std::unique_ptr<OutputBuffer> batch_summary_out;
  std::unique_ptr<OutputBuffer> overlimits_out;
  if (options.write_outputs) {
    std::error_code ec;
    std::filesystem::create_directories(options.output_dir, ec);
    if (ec) {
      throw AppError(ErrorCode::Io,
                     "cannot create output directory: " + options.output_dir);
    }
    run.coefficients_path = options.output_dir + "/coefficients.csv";
    run.batch_summary_path = options.output_dir + "/batch_summary.csv";
    run.overlimits_path = options.output_dir + "/overlimits.csv";
    run.summary_path = options.output_dir + "/summary.json";

    coefficients_out = std::make_unique<OutputBuffer>(run.coefficients_path);
    batch_summary_out = std::make_unique<OutputBuffer>(run.batch_summary_path);
    overlimits_out = std::make_unique<OutputBuffer>(run.overlimits_path);
    coefficients_out->put(
        "batch_index,batch_id,point_index,coefficient,status\n");
    batch_summary_out->put(
        "batch_index,batch_id,points,ok_points,out_of_range_points,"
        "invalid_points,compared_points,within_1e-6,within_1e-3,"
        "overlimit_total,overlimit_listed,overlimit_dropped,ratio_1e-6,"
        "ratio_1e-3,max_abs_error,mean_abs_error,elapsed_ms\n");
    overlimits_out->put(
        "batch_index,batch_id,point_index,temperature,traffic,age,"
        "coefficient,reference,abs_error,status\n");
  }

  std::vector<BatchLocation> split_reference;
  const std::vector<BatchLocation>* reference_locations = nullptr;
  std::vector<int> reference_mapping;
  if (options.references != nullptr) {
    if (options.references->batch_count() == 1 &&
        options.references->total_points() == options.queries->total_points()) {
      std::vector<std::uint64_t> counts;
      counts.reserve(options.queries->batch_count());
      for (const BatchLocation& location : options.queries->batches()) {
        counts.push_back(location.point_count);
      }
      split_reference = split_location_by_counts(
          options.references->batches().front(), counts);
      reference_locations = &split_reference;
      reference_mapping.resize(options.queries->batch_count());
      for (std::size_t i = 0; i < reference_mapping.size(); ++i) {
        reference_mapping[i] = static_cast<int>(i);
      }
    } else {
      reference_mapping =
          map_reference_batches(*options.queries, *options.references);
      reference_locations = &options.references->batches();
    }
  }

  std::size_t worker_threads = options.config.worker_threads;
  if (worker_threads == 0) {
    worker_threads = std::thread::hardware_concurrency();
  }
  if (worker_threads == 0) {
    worker_threads = 4;
  }
  worker_threads = std::min<std::size_t>(16, std::max<std::size_t>(1, worker_threads));

  std::uint64_t max_batch_points = 0;
  std::uint64_t max_query_batch_bytes = 0;
  for (const BatchLocation& location : options.queries->batches()) {
    max_batch_points = std::max(max_batch_points, location.point_count);
    max_query_batch_bytes = std::max(
        max_query_batch_bytes, location.end_offset - location.offset);
  }
  std::uint64_t max_reference_batch_bytes = 0;
  if (options.references != nullptr && reference_locations != nullptr) {
    for (std::size_t i = 0; i < options.queries->batch_count(); ++i) {
      const int mapped_index = reference_mapping[i];
      if (mapped_index >= 0) {
        const BatchLocation& location =
            (*reference_locations)[static_cast<std::size_t>(mapped_index)];
        max_reference_batch_bytes = std::max(
            max_reference_batch_bytes, location.end_offset - location.offset);
      }
    }
  } else if (options.queries->has_expected_column()) {
    max_reference_batch_bytes =
        static_cast<std::uint64_t>(max_batch_points) * sizeof(double);
  }
  run.input_logical_bytes =
      options.grid->node_count() * sizeof(double) +
      (options.grid->axes()[0].size() + options.grid->axes()[1].size() +
       options.grid->axes()[2].size()) *
          sizeof(double) +
      static_cast<std::size_t>(max_query_batch_bytes) +
      static_cast<std::size_t>(max_reference_batch_bytes);

  std::vector<ParsedQueryPoint> query_points(
      static_cast<std::size_t>(max_batch_points));
  std::vector<ParsedReferencePoint> reference_points(
      static_cast<std::size_t>(max_batch_points));
  std::vector<ChunkOutput> scratch_chunks(worker_threads);
  const std::size_t estimated_chunk_rows =
      (static_cast<std::size_t>(max_batch_points) + worker_threads - 1U) /
          worker_threads +
      64U;
  for (ChunkOutput& chunk : scratch_chunks) {
    chunk.rows.reserve(estimated_chunk_rows * 48U);
  }

  std::vector<double> timings;
  timings.reserve(options.queries->batch_count());
  const bool profile = std::getenv("BRIDGE_PROFILE") != nullptr;

  for (std::size_t batch_ordinal = 0;
       batch_ordinal < options.queries->batch_count(); ++batch_ordinal) {
    const BatchLocation& query_location = options.queries->batches()[batch_ordinal];
    const std::uint64_t display_batch_index = batch_ordinal + 1;
    const auto start = Clock::now();

    load_query_batch_into(query_location, options.queries->layout(),
                          worker_threads, query_points);
    const auto query_loaded = Clock::now();
    bool external_reference = options.references != nullptr;
    bool compare_point_ids = false;
    if (external_reference) {
      const int mapped_index = reference_mapping[batch_ordinal];
      if (mapped_index < 0 || reference_locations == nullptr) {
        throw AppError(ErrorCode::Reference,
                       "internal reference mapping failure for batch " +
                           query_location.batch_id);
      }
      const BatchLocation& reference_location =
          (*reference_locations)[static_cast<std::size_t>(mapped_index)];
      load_reference_batch_into(reference_location,
                                options.references->layout(), worker_threads,
                                reference_points);
      const auto reference_loaded = Clock::now();
      if (reference_points.size() != query_points.size()) {
        throw AppError(ErrorCode::Reference,
                       "reference batch " + reference_location.batch_id +
                           " has " + std::to_string(reference_points.size()) +
                           " points but query batch " +
                           query_location.batch_id + " has " +
                           std::to_string(query_points.size()));
      }
      compare_point_ids = options.queries->layout().point_id >= 0 &&
                          options.references->layout().point_id >= 0;
      if (profile) {
        std::cerr << "profile batch " << display_batch_index
                  << " query_load_ms="
                  << std::chrono::duration<double, std::milli>(
                         query_loaded - start).count()
                  << " ref_load_ms="
                  << std::chrono::duration<double, std::milli>(
                         reference_loaded - query_loaded).count()
                  << "\n";
      }
    }

    const std::size_t point_count = query_points.size();
    std::size_t chunk_count = std::min<std::size_t>(
        worker_threads, std::max<std::size_t>(1, (point_count + 9999U) / 10000U));
    if (chunk_count > point_count && point_count > 0) {
      chunk_count = point_count;
    }
    std::vector<ChunkOutput>& chunks = scratch_chunks;
    for (std::size_t chunk = 0; chunk < chunk_count; ++chunk) {
      chunks[chunk].rows.clear();
    }
    std::vector<std::exception_ptr> errors(chunk_count);
    const std::string row_prefix =
        std::to_string(display_batch_index) + "," +
        csv_escape(query_location.batch_id) + ",";
    auto run_chunk = [&](std::size_t index) {
      const std::size_t begin = point_count * index / chunk_count;
      const std::size_t end = point_count * (index + 1) / chunk_count;
      process_chunk(query_points.data(),
                    reference_points.empty() ? nullptr : reference_points.data(),
                    external_reference, compare_point_ids, begin, end,
                    *options.grid, options.config, display_batch_index,
                    query_location.batch_id, row_prefix, chunks[index]);
    };

    if (chunk_count <= 1) {
      run_chunk(0);
    } else {
      std::vector<std::thread> workers;
      workers.reserve(chunk_count);
      for (std::size_t chunk = 0; chunk < chunk_count; ++chunk) {
        workers.emplace_back([&, chunk]() {
          try {
            run_chunk(chunk);
          } catch (...) {
            errors[chunk] = std::current_exception();
          }
        });
      }
      for (std::thread& worker : workers) {
        worker.join();
      }
      for (const std::exception_ptr& error : errors) {
        if (error) {
          std::rethrow_exception(error);
        }
      }
    }
    const auto chunks_done = Clock::now();

    BatchRunResult batch_result;
    batch_result.batch_id = query_location.batch_id;
    batch_result.point_count = query_location.point_count;
    for (std::size_t chunk_index = 0; chunk_index < chunk_count;
         ++chunk_index) {
      ChunkOutput& chunk = chunks[chunk_index];
      if (coefficients_out) {
        coefficients_out->put(chunk.rows);
      }
      merge_batch_reports(batch_result.report, std::move(chunk.report),
                          options.config.overlimit_cap);
    }
    if (batch_result.report.points != query_location.point_count) {
      throw AppError(ErrorCode::Parse,
                     "query batch " + query_location.batch_id +
                         " row count changed between scan and conversion");
    }
    if (batch_summary_out) {
      write_batch_summary_row(*batch_summary_out, display_batch_index,
                              batch_result);
    }
    if (overlimits_out) {
      write_overlimits(*overlimits_out, display_batch_index,
                       batch_result.report);
    }
    if (coefficients_out) {
      coefficients_out->flush();
      batch_summary_out->flush();
      overlimits_out->flush();
    }
    const auto end = Clock::now();
    if (profile) {
      std::cerr << "profile batch " << display_batch_index
                << " chunks_ms="
                << std::chrono::duration<double, std::milli>(
                       chunks_done - query_loaded).count()
                << " report_write_ms="
                << std::chrono::duration<double, std::milli>(end - chunks_done)
                       .count()
                << " total_ms="
                << std::chrono::duration<double, std::milli>(end - start).count()
                << "\n";
    }
    batch_result.elapsed_ms =
        std::chrono::duration<double, std::milli>(end - start).count();
    timings.push_back(batch_result.elapsed_ms);

    run.total_points += batch_result.report.points;
    run.total_compared += batch_result.report.compared_points;
    run.total_within_tight += batch_result.report.within_tight;
    run.total_within_loose += batch_result.report.within_loose;
    run.total_overlimit += batch_result.report.overlimit_total;
    run.total_out_of_range += batch_result.report.out_of_range_points;
    run.total_invalid_input += batch_result.report.invalid_input_points;
    run.total_non_finite += batch_result.report.non_finite_points;
    run.total_reference_missing += batch_result.report.reference_missing_points;
    run.batches.push_back(std::move(batch_result));
  }

  bool all_batches_accuracy = run.reference_evaluated;
  for (const BatchRunResult& batch : run.batches) {
    all_batches_accuracy =
        all_batches_accuracy &&
        batch.report.accuracy_ok(options.config.error_policy);
  }
  run.accuracy_pass = all_batches_accuracy && run.total_compared > 0;

  run.p95_ms = percentile95_ms(timings);
  run.max_batch_ms = timings.empty()
                         ? 0.0
                         : *std::max_element(timings.begin(), timings.end());
  run.slowest_over_p95 =
      run.p95_ms > 0.0 ? run.max_batch_ms / run.p95_ms : 0.0;
  run.latency_pass = run.p95_ms <= options.config.p95_limit_ms &&
                     run.slowest_over_p95 <= options.config.max_batch_factor;

  const MemorySnapshot memory = read_memory_snapshot();
  run.peak_rss_bytes = std::max(run.peak_rss_bytes, memory.peak_bytes);
  run.current_rss_bytes = memory.current_bytes;
  run.peak_rss_mib = static_cast<double>(run.peak_rss_bytes) / kMiB;
  run.current_rss_mib = static_cast<double>(run.current_rss_bytes) / kMiB;
  run.input_baseline_mib =
      static_cast<double>(run.input_logical_bytes) / kMiB;
  const double increment_bytes =
      static_cast<double>(run.peak_rss_bytes) -
      static_cast<double>(run.input_logical_bytes);
  run.working_increment_mib =
      std::max(0.0, increment_bytes / kMiB);

  run.working_increment_pass =
      run.working_increment_mib <= options.config.max_increment_mib;
  const bool batch_factor_pass =
      run.slowest_over_p95 <= options.config.max_batch_factor;
  run.tier_a_pass = run.latency_pass && batch_factor_pass &&
                    run.p95_ms <= 180.0 &&
                    run.current_rss_mib <= options.config.rss_tier_a_mib &&
                    run.peak_rss_mib <= options.config.rss_tier_a_mib &&
                    run.working_increment_pass;
  run.tier_b_pass = batch_factor_pass && run.p95_ms <= 90.0 &&
                    run.current_rss_mib <= options.config.rss_tier_b_mib &&
                    run.peak_rss_mib <= options.config.rss_tier_b_mib &&
                    run.working_increment_pass;
  run.resource_pass = run.tier_a_pass || run.tier_b_pass;
  run.boundary_pass =
      run.total_invalid_input == 0 && run.total_non_finite == 0;
  run.pass = run.accuracy_pass && run.boundary_pass && run.resource_pass;

  if (options.write_outputs) {
    write_summary_json(options, run, run.summary_path);
  }
  return run;
}

}  // namespace bridge
