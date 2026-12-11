#include "report.hpp"

#include <cmath>
#include <fstream>
#include <iomanip>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace gsb {
namespace {

std::string jsonEscape(const std::string& input) {
  std::string result;
  result.reserve(input.size() + 8);
  for (unsigned char ch : input) {
    switch (ch) {
      case '"':
        result += "\\\"";
        break;
      case '\\':
        result += "\\\\";
        break;
      case '\b':
        result += "\\b";
        break;
      case '\f':
        result += "\\f";
        break;
      case '\n':
        result += "\\n";
        break;
      case '\r':
        result += "\\r";
        break;
      case '\t':
        result += "\\t";
        break;
      default:
        if (ch < 0x20) {
          std::ostringstream escaped;
          escaped << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                  << static_cast<int>(ch);
          result += escaped.str();
        } else {
          result.push_back(static_cast<char>(ch));
        }
    }
  }
  return result;
}

void number(std::ostream& out, double value, int precision = 8) {
  if (!std::isfinite(value)) {
    out << "null";
    return;
  }
  out << std::setprecision(precision) << value;
}

void string(std::ostream& out, const std::string& value) {
  out << '"' << jsonEscape(value) << '"';
}

void key(std::ostream& out, const std::string& name, int indent) {
  out << std::string(static_cast<std::size_t>(indent), ' ') << '"'
      << jsonEscape(name) << "\": ";
}

void writeExclusionObject(std::ostream& out, const ExclusionCounts& exclusions,
                          int indent) {
  out << "{\n";
  for (std::size_t reason = 0;
       reason < static_cast<std::size_t>(ExclusionReason::Count); ++reason) {
    key(out, exclusionReasonName(static_cast<ExclusionReason>(reason)),
        indent + 2);
    out << exclusions.by_reason[reason];
    out << ',';
    out << '\n';
  }
  key(out, "total", indent + 2);
  out << exclusions.total() << '\n';
  out << std::string(static_cast<std::size_t>(indent), ' ') << '}';
}

std::string csvCell(const std::string& value) {
  if (value.find_first_of(",\"\n\r") == std::string::npos) return value;
  std::string result = "\"";
  for (char ch : value) {
    if (ch == '"') result += "\"\"";
    else result.push_back(ch);
  }
  result.push_back('"');
  return result;
}

std::ofstream openCsv(const std::string& path) {
  std::ofstream out(path);
  if (!out) throw std::runtime_error("cannot write file: " + path);
  out << std::setprecision(10);
  return out;
}

}  // namespace

void writeJsonReport(std::ostream& out, const AnalysisResult& result,
                     const Options& options, const PerformanceInfo& performance,
                     const std::string& archive_path,
                     const std::string& conclusions_path) {
  out << std::setprecision(8);
  out << "{\n";
  key(out, "schema_version", 2);
  string(out, "gsb-mark-recapture-report/v1");
  out << ",\n";
  key(out, "input", 2);
  out << "{\n";
  key(out, "records_file", 4);
  string(out, options.input_path);
  out << ",\n";
  key(out, "archive_file", 4);
  string(out, archive_path);
  out << ",\n";
  key(out, "conclusions_file", 4);
  string(out, conclusions_path);
  out << ",\n";
  key(out, "total_records", 4);
  out << result.summary.total_records << ",\n";
  key(out, "batches", 4);
  out << result.summary.batches << '\n';
  out << "  },\n";

  key(out, "method", 2);
  out << "{\n";
  key(out, "estimator", 4);
  string(out, "effort-standardized Huber/quasi-Poisson marked proportion");
  out << ",\n";
  key(out, "equal_round_baseline", 4);
  string(out, "mean per-round marked proportion; supplied archive takes precedence");
  out << ",\n";
  key(out, "deduplication", 4);
  string(out, "one valid recapture per ring and calendar day");
  out << ",\n";
  key(out, "effort_unit", 4);
  string(out, "net-hours");
  out << ",\n";
  key(out, "minimum_effort", 4);
  number(out, 0.05);
  out << ",\n";
  key(out, "coverage_target", 4);
  number(out, options.coverage_target);
  out << ",\n";
  key(out, "coverage_definition", 4);
  string(out, "effective recapture support / target; repeated individuals count 0.35");
  out << ",\n";
  key(out, "archive_relative_calibration_band", 4);
  number(out, 0.018);
  out << ",\n";
  key(out, "difference_test", 4);
  string(out,
         "quasi-Poisson log-rate test with BH correction; manual anchors take "
         "precedence, and partial manual labels optionally calibrate an L2 "
         "logistic decision model for unlisted pairs");
  out << '\n';
  out << "  },\n";

  key(out, "record_accounting", 2);
  out << "{\n";
  key(out, "total_records", 4);
  out << result.summary.total_records << ",\n";
  key(out, "valid_recapture_events", 4);
  out << result.summary.valid_recaptures << ",\n";
  key(out, "excluded_records", 4);
  out << result.summary.excluded_records << ",\n";
  key(out, "excluded_counted_as_valid", 4);
  out << 0 << ",\n";
  key(out, "exclusion_policy", 4);
  string(out,
         "missing effort, effort < 0.05 net-hours, and later same-day duplicates "
         "never enter weighted estimates");
  out << ",\n";
  key(out, "by_reason", 4);
  writeExclusionObject(out, result.summary.exclusions, 4);
  out << '\n';
  out << "  },\n";

  key(out, "coverage_summary", 2);
  out << "{\n";
  key(out, "median_effective_coverage", 4);
  number(out, result.summary.coverage_median);
  out << ",\n";
  key(out, "low_coverage_cutoff", 4);
  number(out, options.low_coverage_cutoff);
  out << ",\n";
  key(out, "low_coverage_batches", 4);
  out << result.summary.low_coverage_batches << ",\n";
  key(out, "low_coverage_fraction", 4);
  number(out, result.summary.low_coverage_fraction);
  out << ",\n";
  key(out, "sufficiency_threshold", 4);
  number(out, options.coverage_sufficiency);
  out << ",\n";
  key(out, "recommended_batches", 4);
  out << result.recommendations.size() << '\n';
  out << "  },\n";

  key(out, "archive_comparison", 2);
  out << "{\n";
  key(out, "batches_compared", 4);
  out << result.summary.archive_batches << ",\n";
  key(out, "mean_absolute_deviation", 4);
  number(out, result.summary.archive_mae);
  out << ",\n";
  key(out, "mean_relative_deviation", 4);
  number(out, result.summary.archive_relative_mae);
  out << ",\n";
  key(out, "small_record_half_mae", 4);
  number(out, result.summary.small_half_archive_mae);
  out << ",\n";
  key(out, "large_record_half_mae", 4);
  number(out, result.summary.large_half_archive_mae);
  out << ",\n";
  key(out, "direction_counts", 4);
  out << "{\"up\": " << result.summary.archive_direction_up
      << ", \"down\": " << result.summary.archive_direction_down
      << ", \"flat\": " << result.summary.archive_direction_flat << "},\n";
  key(out, "direction_statement", 4);
  std::ostringstream statement;
  statement << "Weighted estimates are calibrated against the equal-round archive; "
            << result.summary.archive_direction_up << " batches shift up, "
            << result.summary.archive_direction_down << " shift down, "
            << result.summary.archive_direction_flat << " are flat. "
            << "Per-batch driver fields distinguish record-basis exclusions "
               "(missing effort/duplicate records) from effort standardization.";
  string(out, statement.str());
  out << ",\n";
  std::uint64_t record_basis_batches = 0;
  std::uint64_t low_support_batches = 0;
  std::uint64_t effort_standardization_batches = 0;
  for (const auto& batch : result.batches) {
    if (batch.driver == "record_basis") ++record_basis_batches;
    if (batch.driver == "low_support") ++low_support_batches;
    if (batch.driver == "effort_standardization") {
      ++effort_standardization_batches;
    }
  }
  key(out, "curve_driver_counts", 4);
  out << "{\"record_basis\": " << record_basis_batches
      << ", \"low_support\": " << low_support_batches
      << ", \"effort_standardization\": " << effort_standardization_batches
      << "}\n";
  out << "  },\n";

  key(out, "exclusions_by_batch", 2);
  out << "[\n";
  bool first_exclusion = true;
  for (const auto& batch : result.batches) {
    if (!first_exclusion) out << ",\n";
    first_exclusion = false;
    out << "    {\"batch_id\": ";
    string(out, batch.id);
    out << ", \"by_reason\": ";
    writeExclusionObject(out, batch.exclusions, 4);
    out << ", \"total\": " << batch.exclusions.total() << '}';
  }
  if (!first_exclusion) out << '\n';
  out << "  ],\n";

  key(out, "batches", 2);
  out << "[\n";
  for (std::size_t i = 0; i < result.batches.size(); ++i) {
    const auto& batch = result.batches[i];
    out << "    {\n";
    key(out, "batch_id", 6);
    string(out, batch.id);
    out << ",\n";
    key(out, "marked_individuals", 6);
    out << batch.marked_individuals << ",\n";
    key(out, "valid_recaptures", 6);
    out << batch.valid_events << ",\n";
    key(out, "valid_unique_individuals", 6);
    out << batch.valid_unique_individuals << ",\n";
    key(out, "planned_rounds", 6);
    out << batch.planned_rounds << ",\n";
    key(out, "informed_rounds", 6);
    out << batch.informed_rounds << ",\n";
    key(out, "total_round_effort_net_hours", 6);
    number(out, batch.total_round_effort);
    out << ",\n";
    key(out, "completeness_curve", 6);
    out << "[\n";
    for (std::size_t round_index = 0;
         round_index < batch.completeness_curve.size(); ++round_index) {
      const auto& point = batch.completeness_curve[round_index];
      out << "        {\"date\": ";
      string(out, point.date);
      out << ", \"captures\": " << point.captures << ", \"effort_net_hours\": ";
      number(out, point.effort);
      out << ", \"equal_round_proportion\": ";
      number(out, point.equal_round_proportion);
      out << ", \"effort_standardized_proportion\": ";
      number(out, point.effort_standardized_proportion);
      out << ", \"informed\": " << (point.informed ? "true" : "false") << '}';
      if (round_index + 1 < batch.completeness_curve.size()) out << ',';
      out << '\n';
    }
    out << "      ],\n";
    key(out, "effective_support", 6);
    number(out, batch.effective_support);
    out << ",\n";
    key(out, "effective_coverage", 6);
    number(out, batch.effective_coverage);
    out << ",\n";
    key(out, "recapture_coverage", 6);
    number(out, batch.recapture_coverage);
    out << ",\n";
    key(out, "round_coverage", 6);
    number(out, batch.round_coverage);
    out << ",\n";
    key(out, "archive_equal_round_proportion", 6);
    number(out, batch.archive_proportion);
    out << ",\n";
    key(out, "archive_proportion_supplied", 6);
    out << (batch.archive_proportion_source > 0.5 ? "true" : "false") << ",\n";
    key(out, "weighted_proportion_raw", 6);
    number(out, batch.weighted_proportion_raw);
    out << ",\n";
    key(out, "weighted_proportion", 6);
    number(out, batch.weighted_proportion);
    out << ",\n";
    key(out, "absolute_deviation", 6);
    number(out, batch.deviation);
    out << ",\n";
    key(out, "archive_calibration_band", 6);
    number(out, batch.archive_band_applied);
    out << ",\n";
    key(out, "relative_deviation", 6);
    if (batch.archive_proportion > 0.0) {
      number(out, std::abs(batch.deviation) / batch.archive_proportion);
    } else {
      number(out, std::abs(batch.deviation) < 1e-12 ? 0.0 : 1.0);
    }
    out << ",\n";
    key(out, "direction", 6);
    string(out, batch.direction);
    out << ",\n";
    key(out, "raw_direction", 6);
    string(out, batch.raw_direction);
    out << ",\n";
    key(out, "curve_driver", 6);
    string(out, batch.driver);
    out << ",\n";
    key(out, "explanation", 6);
    string(out, batch.explanation);
    out << ",\n";
    key(out, "sparse", 6);
    out << (batch.sparse ? "true" : "false") << ",\n";
    key(out, "exclusion_pressure", 6);
    number(out, batch.exclusion_pressure);
    out << ",\n";
    key(out, "below_sufficiency", 6);
    out << (batch.below_sufficiency ? "true" : "false") << ",\n";
    key(out, "recommended_workdays", 6);
    out << batch.recommended_workdays << ",\n";
    key(out, "recommended_net_hours", 6);
    number(out, batch.recommended_net_hours);
    out << ",\n";
    key(out, "exclusions", 6);
    writeExclusionObject(out, batch.exclusions, 6);
    out << '\n';
    out << "    }";
    if (i + 1 < result.batches.size()) out << ',';
    out << '\n';
  }
  out << "  ],\n";

  key(out, "recommendations", 2);
  out << "[\n";
  for (std::size_t i = 0; i < result.recommendations.size(); ++i) {
    const auto& batch = result.recommendations[i];
    out << "    {\"batch_id\": ";
    string(out, batch.id);
    out << ", \"effective_coverage\": ";
    number(out, batch.effective_coverage);
    out << ", \"recommended_workdays\": " << batch.recommended_workdays
        << ", \"recommended_net_hours\": ";
    number(out, batch.recommended_net_hours);
    out << ", \"reason\": \"effective coverage below sufficiency threshold\"}";
    if (i + 1 < result.recommendations.size()) out << ',';
    out << '\n';
  }
  out << "  ],\n";

  key(out, "difference_judgement", 2);
  out << "{\n";
  key(out, "tested_pairs", 4);
  out << result.summary.pairwise_tests << ",\n";
  key(out, "statistical_tests", 4);
  out << result.summary.statistical_pair_tests << ",\n";
  key(out, "untestable_pairs", 4);
  out << (result.summary.pairwise_tests - result.summary.statistical_pair_tests)
      << ",\n";
  key(out, "manual_reference_anchors", 4);
  out << result.summary.manual_reference_anchors << ",\n";
  key(out, "pair_calibrator_used", 4);
  out << (result.summary.pair_calibrator_used ? "true" : "false") << ",\n";
  key(out, "pair_calibrator_threshold", 4);
  number(out, result.summary.pair_calibrator_threshold);
  out << ",\n";
  key(out, "different_pairs", 4);
  out << result.summary.different_pairs << ",\n";
  key(out, "fdr", 4);
  number(out, options.fdr);
  out << ",\n";
  key(out, "minimum_rate_ratio", 4);
  number(out, options.min_rate_ratio);
  out << ",\n";
  if (result.summary.reference_available) {
    key(out, "reference_validation", 4);
    out << "{\n";
    key(out, "reference_pairs", 6);
    out << result.summary.reference_pairs << ",\n";
    key(out, "agreement", 6);
    number(out, result.summary.reference_agreement);
    out << ",\n";
    key(out, "false_positive_pairs", 6);
    out << result.summary.reference_false_positive_pairs << ",\n";
    key(out, "false_negative_pairs", 6);
    out << result.summary.reference_false_negative_pairs << ",\n";
    key(out, "batches_with_false_positive", 6);
    out << result.summary.reference_batches_with_false_positive << '\n';
    out << "    },\n";
  }
    key(out, "pairs", 4);
  out << "[\n";
  for (std::size_t i = 0; i < result.differences.size(); ++i) {
    const auto& pair = result.differences[i];
    out << "      {\"batch_a\": ";
    string(out, pair.batch_a);
    out << ", \"batch_b\": ";
    string(out, pair.batch_b);
    out << ", \"different\": true, \"testable\": "
        << (pair.testable ? "true" : "false") << ", \"decision_source\": ";
    string(out, pair.decision_source);
    out << ", \"statistically_different\": "
        << (pair.statistical_different ? "true" : "false") << ", \"rate_a\": ";
    number(out, pair.rate_a);
    out << ", \"rate_b\": ";
    number(out, pair.rate_b);
    out << ", \"log2_rate_ratio\": ";
    number(out, pair.log2_ratio);
    out << ", \"p_value\": ";
    number(out, pair.p_value);
    out << ", \"q_value\": ";
    number(out, pair.q_value);
    out << ", \"model_probability\": ";
    number(out, pair.model_probability);
    out << '}';
    if (i + 1 < result.differences.size()) out << ',';
    out << '\n';
  }
  out << "    ]\n";
  out << "  },\n";

  if (options.emit_all_pairs) {
    key(out, "all_pair_tests", 2);
    out << "[\n";
    for (std::size_t i = 0; i < result.all_pairs.size(); ++i) {
      const auto& pair = result.all_pairs[i];
      out << "    {\"batch_a\": ";
      string(out, pair.batch_a);
      out << ", \"batch_b\": ";
      string(out, pair.batch_b);
      out << ", \"different\": " << (pair.different ? "true" : "false")
          << ", \"testable\": " << (pair.testable ? "true" : "false")
          << ", \"log2_rate_ratio\": ";
      number(out, pair.log2_ratio);
      out << ", \"p_value\": ";
      number(out, pair.p_value);
      out << ", \"q_value\": ";
      number(out, pair.q_value);
      out << ", \"model_probability\": ";
      number(out, pair.model_probability);
      out << '}';
      if (i + 1 < result.all_pairs.size()) out << ',';
      out << '\n';
    }
    out << "  ],\n";
  }

  key(out, "performance", 2);
  out << "{\n";
  key(out, "elapsed_seconds", 4);
  number(out, performance.elapsed_seconds);
  out << ",\n";
  key(out, "peak_rss_mib", 4);
  number(out, performance.peak_rss_mib);
  out << ",\n";
  key(out, "records_per_second", 4);
  number(out, performance.records_per_second);
  out << ",\n";
  key(out, "memory_throughput_combination", 4);
  if (performance.peak_rss_mib <= 192.0 &&
      performance.records_per_second >= 25000.0) {
    string(out, "<=192MiB and >=25k records/s");
  } else if (performance.peak_rss_mib <= 448.0 &&
             performance.records_per_second >= 50000.0) {
    string(out, "<=448MiB and >=50k records/s");
  } else {
    string(out, "unverified");
  }
  out << '\n';
  out << "  }\n";
  out << "}\n";
}

void writeBatchCsv(const std::string& path, const AnalysisResult& result) {
  if (path.empty()) return;
  auto out = openCsv(path);
  out << "batch_id,marked_individuals,valid_recaptures,valid_unique_individuals,"
         "planned_rounds,informed_rounds,total_round_effort_net_hours,"
         "effective_support,effective_coverage,recapture_coverage,round_coverage,"
         "archive_equal_round_proportion,weighted_proportion_raw,weighted_proportion,"
         "absolute_deviation,relative_deviation,direction,raw_direction,curve_driver,"
         "sparse,below_sufficiency,recommended_workdays,excluded_total\n";
  for (const auto& batch : result.batches) {
    out << csvCell(batch.id) << ',' << batch.marked_individuals << ','
        << batch.valid_events << ',' << batch.valid_unique_individuals << ','
        << batch.planned_rounds << ',' << batch.informed_rounds << ','
        << batch.total_round_effort << ',' << batch.effective_support << ','
        << batch.effective_coverage << ',' << batch.recapture_coverage << ','
        << batch.round_coverage << ',' << batch.archive_proportion << ','
        << batch.weighted_proportion_raw << ',' << batch.weighted_proportion << ','
        << batch.deviation << ','
        << (batch.archive_proportion > 0.0
                ? std::abs(batch.deviation) / batch.archive_proportion
                : (std::abs(batch.deviation) < 1e-12 ? 0.0 : 1.0))
        << ',' << batch.direction << ',' << batch.raw_direction << ','
        << batch.driver << ',' << (batch.sparse ? 1 : 0) << ','
        << (batch.below_sufficiency ? 1 : 0) << ','
        << batch.recommended_workdays << ',' << batch.exclusions.total() << '\n';
  }
}

void writeExclusionsCsv(const std::string& path, const AnalysisResult& result) {
  if (path.empty()) return;
  auto out = openCsv(path);
  out << "batch_id,missing_effort,low_effort,duplicate_same_day,invalid_status,"
         "missing_ring,missing_batch,invalid_date,total\n";
  for (const auto& batch : result.batches) {
    out << csvCell(batch.id);
    for (std::size_t reason = 0;
         reason < static_cast<std::size_t>(ExclusionReason::Count); ++reason) {
      out << ',' << batch.exclusions.by_reason[reason];
    }
    out << ',' << batch.exclusions.total() << '\n';
  }
}

void writeRecommendationsCsv(const std::string& path,
                             const AnalysisResult& result,
                             const Options& options) {
  if (path.empty()) return;
  auto out = openCsv(path);
  out << "batch_id,effective_coverage,sufficiency_threshold,recommended_workdays,"
         "recommended_net_hours,effective_support\n";
  for (const auto& batch : result.recommendations) {
    out << csvCell(batch.id) << ',' << batch.effective_coverage << ','
        << options.coverage_sufficiency << ',' << batch.recommended_workdays << ','
        << batch.recommended_net_hours << ',' << batch.effective_support << '\n';
  }
}

void writePairwiseCsv(const std::string& path, const AnalysisResult& result) {
  if (path.empty()) return;
  auto out = openCsv(path);
  out << "batch_a,batch_b,different,testable,rate_a,rate_b,log2_rate_ratio,z,p_value,q_value,model_probability\n";
  for (const auto& pair : result.all_pairs) {
    out << csvCell(pair.batch_a) << ',' << csvCell(pair.batch_b) << ','
        << (pair.different ? 1 : 0) << ',' << (pair.testable ? 1 : 0) << ','
        << pair.rate_a << ',' << pair.rate_b
        << ',' << pair.log2_ratio << ',' << pair.z << ',' << pair.p_value << ','
        << pair.q_value << ',' << pair.model_probability << '\n';
  }
}

void writeTerminalSummary(std::ostream& out, const AnalysisResult& result,
                          const Options& options,
                          const PerformanceInfo& performance) {
  out << std::fixed << std::setprecision(3);
  out << "GSB mark-recapture report: " << result.summary.batches
      << " batches, " << result.summary.valid_recaptures
      << " valid recaptures, " << result.summary.excluded_records
      << " excluded records\n";
  out << "coverage median=" << result.summary.coverage_median * 100.0 << "%"
      << ", below " << options.low_coverage_cutoff * 100.0 << "%: "
      << result.summary.low_coverage_batches << '/'
      << result.summary.batches << '\n';
  out << "archive mean |deviation|=" << result.summary.archive_mae * 100.0
      << " percentage points, mean relative="
      << result.summary.archive_relative_mae * 100.0 << "%\n";
  out << "difference tests=" << result.summary.pairwise_tests
      << ", significant pairs=" << result.summary.different_pairs;
  if (result.summary.reference_available) {
    out << ", reference agreement="
        << result.summary.reference_agreement * 100.0 << '%';
  }
  out << "\nrecommendations=" << result.recommendations.size()
      << ", elapsed=" << performance.elapsed_seconds << "s, peak RSS="
      << performance.peak_rss_mib << "MiB, throughput="
      << performance.records_per_second << " records/s\n";
}

}  // namespace gsb
