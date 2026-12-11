#include "acoustic/engine.hpp"

#include <cmath>
#include <sstream>

namespace acoustic {

namespace {

std::string jsonEscape(const std::string& value) {
  std::ostringstream out;
  out << '"';
  for (unsigned char ch : value) {
    switch (ch) {
      case '"': out << "\\\""; break;
      case '\\': out << "\\\\"; break;
      case '\b': out << "\\b"; break;
      case '\f': out << "\\f"; break;
      case '\n': out << "\\n"; break;
      case '\r': out << "\\r"; break;
      case '\t': out << "\\t"; break;
      default:
        if (ch < 0x20) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
          out << buffer;
        } else {
          out << static_cast<char>(ch);
        }
    }
  }
  out << '"';
  return out.str();
}

std::string num(double value) {
  if (!std::isfinite(value)) return "0";
  std::ostringstream out;
  out.precision(12);
  out << value;
  return out.str();
}

template <class T>
std::string jsonVector(const std::vector<T>& values) {
  std::ostringstream out;
  out << '[';
  for (size_t i = 0; i < values.size(); ++i) {
    if (i) out << ',';
    if constexpr (std::is_same_v<T, std::string>) {
      out << jsonEscape(values[i]);
    } else if constexpr (std::is_integral_v<T>) {
      out << static_cast<long long>(values[i]);
    } else {
      out << num(static_cast<double>(values[i]));
    }
  }
  out << ']';
  return out.str();
}

}  // namespace

std::string writeReportJson(const Report& r) {
  std::ostringstream j;
  j << "{\n";
  j << "  \"schema\": " << jsonEscape(r.schema) << ",\n";
  j << "  \"ok\": " << (r.ok ? "true" : "false") << ",\n";
  if (!r.error.empty()) j << "  \"error\": " << jsonEscape(r.error) << ",\n";
  j << "  \"input\": {\n";
  j << "    \"lines\": " << r.inputLines << ",\n";
  j << "    \"header_lines\": " << r.headerLines << ",\n";
  j << "    \"malformed_lines\": " << r.malformedLines << ",\n";
  j << "    \"duplicate_lines\": " << r.duplicateLines << ",\n";
  j << "    \"unknown_state_lines\": " << r.unknownStateLines << ",\n";
  j << "    \"missing_duration_lines\": " << r.missingDurationLines << ",\n";
  j << "    \"zero_duration_lines\": " << r.zeroDurationLines << ",\n";
  j << "    \"out_of_order_lines\": " << r.outOfOrderLines << ",\n";
  j << "    \"canonical_records\": " << r.canonicalRecords << "\n";
  j << "  },\n";
  j << "  \"retention\": {\n";
  j << "    \"capacity_limit\": " << r.capacity << ",\n";
  j << "    \"count\": " << r.retainedCount << ",\n";
  j << "    \"state_labels\": " << jsonVector(r.stateLabels) << ",\n";
  j << "    \"archive_share\": " << jsonVector(r.archiveShare) << ",\n";
  j << "    \"full_state_count\": " << jsonVector(r.fullStateCount) << ",\n";
  j << "    \"full_state_duration\": " << jsonVector(r.fullStateDuration) << ",\n";
  j << "    \"full_state_share\": " << jsonVector(r.fullStateShare) << ",\n";
  j << "    \"retained_state_count\": " << jsonVector(r.retainedStateCount) << ",\n";
  j << "    \"retained_state_duration\": " << jsonVector(r.retainedStateDuration) << ",\n";
  j << "    \"retained_state_share\": " << jsonVector(r.retainedStateShare) << ",\n";
  j << "    \"abs_dev_pp\": " << jsonVector(r.finalAbsDevPp) << ",\n";
  j << "    \"max_abs_dev_pp\": " << num(r.maxFinalAbsDevPp) << ",\n";
  j << "    \"pass_3pp\": " << (r.passFinal3 ? "true" : "false") << ",\n";
  j << "    \"pass_4pp\": " << (r.passFinal4 ? "true" : "false") << "\n";
  j << "  },\n";

  j << "  \"performance\": {\n";
  j << "    \"process_p50_us\": " << num(r.processP50Us) << ",\n";
  j << "    \"process_p95_us\": " << num(r.processP95Us) << ",\n";
  j << "    \"process_p99_us\": " << num(r.processP99Us) << ",\n";
  j << "    \"process_max_us\": " << num(r.processMaxUs) << ",\n";
  j << "    \"peak_rss_kb\": " << r.peakRssKb << ",\n";
  j << "    \"wall_seconds\": " << num(r.wallSeconds) << ",\n";
  j << "    \"resource_tier\": " << jsonEscape(r.resourceTier) << ",\n";
  j << "    \"tier_a_resource\": " << (r.tierAResource ? "true" : "false") << ",\n";
  j << "    \"tier_b_resource\": " << (r.tierBResource ? "true" : "false") << "\n";
  j << "  },\n";

  j << "  \"periods\": [\n";
  for (size_t i = 0; i < r.periods.size(); ++i) {
    const PeriodReport& p = r.periods[i];
    j << "    {\n";
    j << "      \"index\": " << p.index << ",\n";
    j << "      \"first_line\": " << p.firstLine << ", \"last_line\": " << p.lastLine << ",\n";
    j << "      \"full_count\": " << p.fullCount << ", \"retained_count\": " << p.retainedCount << ",\n";
    j << "      \"full_duration\": " << num(p.fullDuration) << ", \"retained_duration\": " << num(p.retainedDuration) << ",\n";
    j << "      \"anomaly_full\": " << p.anomalyFull << ", \"anomaly_retained\": " << p.anomalyRetained << ",\n";
    j << "      \"anomaly_present\": " << (p.anomalyPresent ? "true" : "false") << ",\n";
    j << "      \"full_share\": " << jsonVector(p.fullShare) << ",\n";
    j << "      \"retained_share\": " << jsonVector(p.retainedShare) << ",\n";
    j << "      \"abs_dev_pp\": " << jsonVector(p.absDevPp) << ",\n";
    j << "      \"max_abs_dev_pp\": " << num(p.maxAbsDevPp) << ",\n";
    j << "      \"pass_6pp\": " << (p.passDev ? "true" : "false") << "\n";
    j << "    }" << (i + 1 == r.periods.size() ? "\n" : ",\n");
  }
  j << "  ],\n";
  j << "  \"period_summary\": {\n";
  j << "    \"anomaly_bins_present\": " << r.anomalyBinsPresent << ",\n";
  j << "    \"anomaly_bins_retained\": " << r.anomalyBinsRetained << ",\n";
  j << "    \"pass_anomaly_at_least_6_bins\": " << (r.passAnomalySixBins ? "true" : "false") << ",\n";
  j << "    \"pass_each_period_6pp\": " << (r.passPeriodDev6 ? "true" : "false") << "\n";
  j << "  },\n";

  j << "  \"anomaly\": {\n";
  j << "    \"state_labels\": " << jsonVector(r.anomalyStateLabels) << ",\n";
  j << "    \"total\": " << r.anomalyTotal << ", \"retained\": " << r.anomalyRetained << ",\n";
  j << "    \"coverage_ratio\": " << num(r.anomalyCoverage) << ",\n";
  j << "    \"pass_90pct\": " << (r.passAnomalyCoverage90 ? "true" : "false") << ",\n";
  j << "    \"devices\": [\n";
  for (size_t i = 0; i < r.anomalyDevices.size(); ++i) {
    const DeviceAnomalyReport& d = r.anomalyDevices[i];
    j << "      {\n";
    j << "        \"device\": " << jsonEscape(d.device) << ",\n";
    j << "        \"anomaly_total\": " << d.anomalyTotal << ", \"anomaly_retained\": " << d.anomalyRetained << ",\n";
    j << "        \"anomaly_coverage\": " << num(d.anomalyCoverage) << ",\n";
    j << "        \"window_denominator\": " << d.windowDenominator << ", \"window_retrieved\": " << d.windowRetrieved << ",\n";
    j << "        \"window_ratio\": " << num(d.windowRatio) << ", \"min_window_ratio\": " << num(d.minWindowRatio) << ",\n";
    j << "        \"anomaly_pass\": " << (d.anomalyPass ? "true" : "false") << ",\n";
    j << "        \"window_pass\": " << (d.windowPass ? "true" : "false") << ",\n";
    j << "        \"windows\": [\n";
    for (size_t k = 0; k < d.windows.size(); ++k) {
      const WindowMetric& w = d.windows[k];
      j << "          {\"device\": " << jsonEscape(w.device)
        << ", \"event_time\": " << num(w.eventTime)
        << ", \"start\": " << num(w.start) << ", \"end\": " << num(w.end)
        << ", \"denominator\": " << w.denominator
        << ", \"retrieved\": " << w.retrieved
        << ", \"ratio\": " << num(w.ratio)
        << "}" << (k + 1 == d.windows.size() ? "\n" : ",\n");
    }
    j << "        ]\n";
    j << "      }" << (i + 1 == r.anomalyDevices.size() ? "\n" : ",\n");
  }
  j << "    ]\n";
  j << "  },\n";

  const DriftReport& dr = r.drift;
  j << "  \"drift\": {\n";
  j << "    \"moments\": " << dr.moments << ",\n";
  j << "    \"violating_moments_gt_5pp\": " << dr.violatingMoments << ",\n";
  j << "    \"violation_rate\": " << num(dr.violationRate) << ",\n";
  j << "    \"max_abs_dev_pp\": " << num(dr.maxAbsDevPp) << ",\n";
  j << "    \"worst_line\": " << dr.worstLine << ",\n";
  j << "    \"window_moments\": " << dr.windowMoments << ",\n";
  j << "    \"window_violating_moments_gt_5pp\": " << dr.windowViolatingMoments << ",\n";
  j << "    \"window_violation_rate\": " << num(dr.windowViolationRate) << ",\n";
  j << "    \"window_max_abs_dev_pp\": " << num(dr.windowMaxAbsDevPp) << ",\n";
  j << "    \"checkpoint_count\": " << dr.checkpoints.size() << ",\n";
  j << "    \"series_path\": \"drift.csv\",\n";
  j << "    \"trace_path\": \"drift_trace.tsv\",\n";
  j << "    \"trace_moments\": " << dr.moments << "\n";
  j << "  },\n";

  j << "  \"queries\": [\n";
  for (size_t i = 0; i < r.queries.size(); ++i) {
    const QueryResult& q = r.queries[i];
    j << "    {\"device\": " << jsonEscape(q.query.device)
      << ", \"start\": " << num(q.query.start) << ", \"end\": " << num(q.query.end)
      << ", \"hits\": " << q.hits.size()
      << ", \"path\": " << jsonEscape(q.outputPath) << "}"
      << (i + 1 == r.queries.size() ? "\n" : ",\n");
  }
  j << "  ],\n";

  j << "  \"decision_counts\": {";
  bool first = true;
  for (const auto& [code, count] : r.decisionCounts) {
    if (!first) j << ',';
    j << jsonEscape(code) << ": " << count;
    first = false;
  }
  j << "},\n";

  j << "  \"checks\": {\n";
  j << "    \"requirement_1_tier_a_3pp\": " << (r.passRequirement1TierA ? "true" : "false") << ",\n";
  j << "    \"requirement_1_tier_b_4pp\": " << (r.passRequirement1TierB ? "true" : "false") << ",\n";
  j << "    \"requirement_2_anomaly_and_windows\": " << (r.passRequirement2 ? "true" : "false") << ",\n";
  j << "    \"requirement_3_long_term_drift\": " << (r.passRequirement3 ? "true" : "false") << ",\n";
  j << "    \"requirement_4_tier_a\": " << (r.passRequirement4TierA ? "true" : "false") << ",\n";
  j << "    \"requirement_4_tier_b\": " << (r.passRequirement4TierB ? "true" : "false") << ",\n";
  j << "    \"requirement_5_periods\": " << (r.passRequirement5 ? "true" : "false") << ",\n";
  j << "    \"requirement_6_query_roundtrip\": " << (r.passRequirement6 ? "true" : "false") << ",\n";
  j << "    \"overall_pass\": " << (r.overallPass ? "true" : "false") << "\n";
  j << "  }\n";
  j << "}\n";
  return j.str();
}

}  // namespace acoustic
