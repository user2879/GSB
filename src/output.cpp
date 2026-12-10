#include "seedlab/output.hpp"

#include "seedlab/kernel.hpp"
#include "seedlab/parser.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>

namespace seedlab {

namespace {

std::string number(double value, int precision = 10) {
  if (!std::isfinite(value)) return {};
  std::ostringstream out;
  out << std::fixed << std::setprecision(precision) << value;
  return out.str();
}

std::string optional_integer(long long value) {
  return value < 0 ? std::string{} : std::to_string(value);
}

std::string boolean(bool value) { return value ? "true" : "false"; }

std::string join_reasons(const std::vector<std::string>& reasons) {
  std::string result;
  for (std::size_t i = 0; i < reasons.size(); ++i) {
    if (i) result.push_back('|');
    result += reasons[i];
  }
  return result;
}

void write_line(std::ofstream& output, const std::vector<std::string>& fields) {
  for (std::size_t i = 0; i < fields.size(); ++i) {
    if (i) output.put(',');
    output << csv_escape(fields[i]);
  }
  output.put('\n');
}

std::ofstream open_output(const std::filesystem::path& path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) throw std::runtime_error("cannot write output file: " + path.string());
  return output;
}

std::string json_escape(const std::string& value) {
  std::string result;
  result.reserve(value.size() + 8);
  for (char ch : value) {
    switch (ch) {
      case '"': result += "\\\""; break;
      case '\\': result += "\\\\"; break;
      case '\b': result += "\\b"; break;
      case '\f': result += "\\f"; break;
      case '\n': result += "\\n"; break;
      case '\r': result += "\\r"; break;
      case '\t': result += "\\t"; break;
      default:
        if (static_cast<unsigned char>(ch) < 0x20) {
          std::ostringstream escaped;
          escaped << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                  << static_cast<int>(static_cast<unsigned char>(ch));
          result += escaped.str();
        } else {
          result.push_back(ch);
        }
    }
  }
  return result;
}

std::string json_number(double value) {
  if (!std::isfinite(value)) return "null";
  std::ostringstream out;
  out << std::setprecision(15) << value;
  return out.str();
}

}  // namespace

OutputPaths write_outputs(const std::filesystem::path& output_dir,
                         const std::vector<BatchResult>& results,
                         const RunSummary& summary) {
  std::error_code error;
  std::filesystem::create_directories(output_dir, error);
  if (error) throw std::runtime_error("cannot create output directory: " + output_dir.string());

  OutputPaths paths;
  paths.directory = output_dir;
  paths.estimates = output_dir / "batch_estimates.csv";
  paths.daily_series = output_dir / "daily_series.csv";
  paths.resample_list = output_dir / "resample_list.csv";
  paths.ranking = output_dir / "ranking.csv";
  paths.events = output_dir / "events.csv";
  paths.summary = output_dir / "summary.json";

  const std::vector<const BatchResult*> by_id = ordered_for_estimates(results);
  const std::vector<const BatchResult*> by_rank = ordered_for_ranking(results);
  std::map<std::string, int> rank_by_id;
  for (std::size_t rank = 0; rank < by_rank.size(); ++rank) {
    rank_by_id[by_rank[rank]->batch_id] = static_cast<int>(rank + 1);
  }

  {
    std::ofstream out = open_output(paths.estimates);
    write_line(out, {"rank", "batch_id", "estimate", "lower", "upper", "confidence",
                     "observation_count", "record_days", "total_germinated",
                     "total_sampled", "min_sample_size", "median_sample_size",
                     "max_sample_size", "last_sample_size", "first_day", "last_day",
                     "span_days", "all_zero", "single_observation", "late_full_germination",
                     "scale_change_count", "interruption_count", "last_shift_index",
                     "post_shift_days", "post_shift_samples", "needs_sampling", "sufficiency",
                     "reasons", "reference_value", "abs_error", "covered"});
    for (const BatchResult* result : by_id) {
      write_line(out, {
          std::to_string(rank_by_id[result->batch_id]), result->batch_id,
          number(result->estimate), number(result->lower), number(result->upper),
          number(result->confidence, 4), std::to_string(result->observation_count),
          std::to_string(result->observation_count), std::to_string(result->total_germinated),
          std::to_string(result->total_samples), std::to_string(result->min_sample),
          number(result->median_sample, 0), std::to_string(result->max_sample),
          std::to_string(result->last_sample), optional_integer(result->first_day),
          optional_integer(result->last_day), std::to_string(result->span_days),
          boolean(result->all_zero), boolean(result->single_observation),
          boolean(result->late_full_germination), std::to_string(result->scale_change_count),
          std::to_string(result->interruption_count),
          result->last_shift_index > 0 ? std::to_string(result->last_shift_index) : std::string{},
          std::to_string(result->post_shift_days), std::to_string(result->post_shift_samples),
          boolean(result->needs_sampling), result->sufficiency, join_reasons(result->reasons),
          result->has_reference ? number(result->reference) : std::string{},
          result->has_reference ? number(result->abs_error) : std::string{},
          result->has_reference ? boolean(result->covered) : std::string{}});
    }
  }

  {
    std::ofstream out = open_output(paths.daily_series);
    write_line(out, {"batch_id", "observation_index", "day", "date", "storage_days",
                     "temperature_band", "sample_size", "germinated_count", "raw_rate",
                     "estimate", "lower", "upper", "regime_id", "scale_change",
                     "interruption_before", "gap_days"});
    for (const BatchResult* result : by_id) {
      for (const DailyPoint& point : result->daily) {
        write_line(out, {result->batch_id, std::to_string(point.observation_index),
                         optional_integer(point.day), point.date,
                         optional_integer(point.storage_days), point.temperature,
                         std::to_string(point.sample_size), std::to_string(point.germinated),
                         number(point.raw_rate), number(point.estimate), number(point.lower),
                         number(point.upper), std::to_string(point.regime_id),
                         boolean(point.scale_change), boolean(point.interruption_before),
                         std::to_string(point.gap_days)});
      }
    }
  }

  {
    std::ofstream out = open_output(paths.resample_list);
    write_line(out, {"batch_id", "priority", "sufficiency", "reasons", "observation_count",
                     "total_samples", "median_sample_size", "last_sample_size",
                     "all_zero", "zero_sparse_sample", "single_observation",
                     "scale_change_count", "last_shift_index", "post_shift_days",
                     "post_shift_samples", "interruption_count", "estimate", "lower",
                     "upper", "reference_value"});
    for (const BatchResult* result : by_id) {
      if (!result->needs_sampling) continue;
      int priority = 100;
      if (result->single_observation) priority = 1;
      else if (result->all_zero) priority = 2;
      else if (result->scale_change_count > 0) priority = 3;
      write_line(out, {result->batch_id, std::to_string(priority), result->sufficiency,
                       join_reasons(result->reasons), std::to_string(result->observation_count),
                       std::to_string(result->total_samples), number(result->median_sample, 0),
                       std::to_string(result->last_sample), boolean(result->all_zero),
                       boolean(result->all_zero && result->median_sample < 100),
                       boolean(result->single_observation),
                       std::to_string(result->scale_change_count),
                       result->last_shift_index > 0 ? std::to_string(result->last_shift_index)
                                                    : std::string{},
                       std::to_string(result->post_shift_days),
                       std::to_string(result->post_shift_samples),
                       std::to_string(result->interruption_count), number(result->estimate),
                       number(result->lower), number(result->upper),
                       result->has_reference ? number(result->reference) : std::string{}});
    }
  }

  {
    std::ofstream out = open_output(paths.ranking);
    write_line(out, {"rank", "batch_id", "estimate", "lower", "upper", "reference_value",
                     "abs_error", "covered", "needs_sampling"});
    for (std::size_t rank = 0; rank < by_rank.size(); ++rank) {
      const BatchResult* result = by_rank[rank];
      write_line(out, {std::to_string(rank + 1), result->batch_id, number(result->estimate),
                       number(result->lower), number(result->upper),
                       result->has_reference ? number(result->reference) : std::string{},
                       result->has_reference ? number(result->abs_error) : std::string{},
                       result->has_reference ? boolean(result->covered) : std::string{},
                       boolean(result->needs_sampling)});
    }
  }

  {
    std::ofstream out = open_output(paths.events);
    write_line(out, {"batch_id", "event_type", "observation_index", "day", "start_day",
                     "end_day", "gap_days", "from_sample", "to_sample", "detail"});
    for (const BatchResult* result : by_id) {
      std::vector<Event> events = result->events;
      std::sort(events.begin(), events.end(), [](const Event& left, const Event& right) {
        if (left.observation_index != right.observation_index)
          return left.observation_index < right.observation_index;
        return left.type < right.type;
      });
      for (const Event& event : events) {
        write_line(out, {event.batch_id, event.type,
                         event.observation_index > 0 ? std::to_string(event.observation_index)
                                                     : std::string{},
                         optional_integer(event.day), optional_integer(event.start_day),
                         optional_integer(event.end_day), std::to_string(event.gap_days),
                         optional_integer(event.from_sample), optional_integer(event.to_sample),
                         event.detail});
      }
    }
  }

  RunSummary written_summary = summary;
  written_summary.output_files = {
      paths.estimates.string(), paths.daily_series.string(), paths.resample_list.string(),
      paths.ranking.string(), paths.events.string(), paths.summary.string()};
  std::ofstream out = open_output(paths.summary);
  out << "{\n";
  out << "  \"schema\": \"seedlab-kernel/v1\",\n";
  out << "  \"batch_count\": " << written_summary.batch_count << ",\n";
  out << "  \"observation_count\": " << written_summary.observation_count << ",\n";
  out << "  \"reference_count\": " << written_summary.reference_count << ",\n";
  out << "  \"elapsed_seconds\": " << json_number(written_summary.elapsed_seconds) << ",\n";
  out << "  \"peak_rss_kib\": " << written_summary.peak_rss_kib << ",\n";
  out << "  \"peak_rss_mib\": " << json_number(written_summary.peak_rss_kib / 1024.0) << ",\n";
  out << "  \"evaluation\": {\n";
  out << "    \"compared_batches\": " << written_summary.evaluation.compared_batches << ",\n";
  out << "    \"mae\": " << json_number(written_summary.evaluation.mae) << ",\n";
  out << "    \"coverage\": " << json_number(written_summary.evaluation.coverage) << ",\n";
  out << "    \"covered_count\": " << written_summary.evaluation.covered_count << ",\n";
  out << "    \"kendall_tau_b\": " << json_number(written_summary.evaluation.kendall_tau_b)
      << ",\n";
  out << "    \"tie_pairs_estimate\": " << written_summary.evaluation.tie_pairs_x << ",\n";
  out << "    \"tie_pairs_reference\": " << written_summary.evaluation.tie_pairs_y << "\n";
  out << "  },\n";
  out << "  \"output_files\": [";
  for (std::size_t i = 0; i < written_summary.output_files.size(); ++i) {
    if (i) out << ", ";
    out << '"' << json_escape(written_summary.output_files[i]) << '"';
  }
  out << "]\n}\n";
  if (!out) throw std::runtime_error("cannot write summary: " + paths.summary.string());

  return paths;
}

}  // namespace seedlab
