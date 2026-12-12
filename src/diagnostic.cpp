#include "rsdiag/diagnostic.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace rsdiag {
namespace {

bool nearly_equal(double actual, std::optional<double> expected,
                  double relative_tolerance, double* absolute_error = nullptr,
                  double* relative_error = nullptr) {
  if (!expected) return true;
  if (!std::isfinite(actual) || !std::isfinite(*expected)) return false;
  const double abs_error = std::abs(actual - *expected);
  // A zero reference has no meaningful relative error, so fall back to an
  // absolute comparison for that single case. For every non-zero reference,
  // use the reference magnitude itself; flooring the denominator at 1 would
  // make the acceptance-rate tolerance orders of magnitude too loose.
  const double scale = std::abs(*expected);
  const double rel_error = scale > 0.0 ? abs_error / scale : abs_error;
  if (absolute_error) *absolute_error = abs_error;
  if (relative_error) *relative_error = rel_error;
  return rel_error <= relative_tolerance;
}

bool reason_matches(const std::string& computed,
                    const std::optional<std::string>& ledger_reason) {
  if (!ledger_reason) return true;
  return normalize_reason_code(computed) == normalize_reason_code(*ledger_reason);
}

std::string lower_ascii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return value;
}

std::string canonical_reason_key(std::string_view value) {
  std::string key = lower_ascii(std::string(value));
  for (char& ch : key) {
    if (!(ch >= 'a' && ch <= 'z') && !(ch >= '0' && ch <= '9')) ch = '_';
  }
  while (!key.empty() && key.front() == '_') key.erase(key.begin());
  while (!key.empty() && key.back() == '_') key.pop_back();
  std::string compact;
  bool previous_underscore = false;
  for (const char ch : key) {
    if (ch == '_') {
      if (!previous_underscore) compact.push_back(ch);
      previous_underscore = true;
    } else {
      compact.push_back(ch);
      previous_underscore = false;
    }
  }
  return compact;
}

void write_nullable_double(std::ostream& out, bool present, double value) {
  if (!present || !std::isfinite(value)) {
    out << "null";
  } else {
    out << json_double(value);
  }
}

void write_string_or_null(std::ostream& out, bool present,
                          const std::string& value) {
  if (present) {
    out << '"' << json_escape(value) << '"';
  } else {
    out << "null";
  }
}

void write_bool(std::ostream& out, bool value) { out << (value ? "true" : "false"); }

void write_summary_fields(std::ostream& out, const Summary& summary,
                          bool has_center, bool has_interval) {
  out << "\"center\":";
  write_nullable_double(out, has_center, summary.center);
  out << ",\"interval_low\":";
  write_nullable_double(out, has_interval, summary.interval.low);
  out << ",\"interval_high\":";
  write_nullable_double(out, has_interval, summary.interval.high);
  out << ",\"standard_deviation\":";
  write_nullable_double(out, summary.n > 0, summary.standard_deviation);
  out << ",\"standard_error\":";
  write_nullable_double(out, summary.n > 1, summary.standard_error);
  out << ",\"critical_value\":";
  write_nullable_double(out, summary.n > 1, summary.critical_value);
  out << ",\"point_interval\":";
  write_bool(out, summary.point_interval);
}

void write_flags(std::ostream& out, const BatchFlags& flags) {
  out << '{';
  auto field = [&out](const char* name, bool value, bool comma) {
    out << '"' << name << "\":" << (value ? "true" : "false");
    if (comma) out << ',';
  };
  field("zero_accept", flags.zero_accept, true);
  field("single_accept", flags.single_accept, true);
  field("constant_values", flags.constant_values, true);
  field("narrow_range", flags.narrow_range, true);
  field("degenerate", flags.degenerate, true);
  field("endpoint_low", flags.endpoint_low, true);
  field("endpoint_high", flags.endpoint_high, true);
  field("endpoint_any", flags.endpoint_any, true);
  field("out_of_domain", flags.out_of_domain, true);
  field("non_finite", flags.non_finite, true);
  field("declared_count_mismatch", flags.declared_count_mismatch, true);
  field("low_acceptance_efficiency", flags.low_acceptance_efficiency, true);
  field("interval_low_clamped", flags.interval_low_clamped, true);
  field("interval_high_clamped", flags.interval_high_clamped, false);
  out << '}';
}

void write_ledger(std::ostream& out, const LedgerEntry& ledger) {
  out << '{';
  out << "\"present\":" << (ledger.present ? "true" : "false");
  out << ",\"accepted_count\":";
  if (ledger.accepted_count) out << *ledger.accepted_count; else out << "null";
  out << ",\"acceptance_rate\":";
  write_nullable_double(out, ledger.acceptance_rate.has_value(),
                        ledger.acceptance_rate.value_or(0.0));
  out << ",\"center\":";
  write_nullable_double(out, ledger.center.has_value(), ledger.center.value_or(0.0));
  out << ",\"interval_low\":";
  write_nullable_double(out, ledger.interval_low.has_value(),
                        ledger.interval_low.value_or(0.0));
  out << ",\"interval_high\":";
  write_nullable_double(out, ledger.interval_high.has_value(),
                        ledger.interval_high.value_or(0.0));
  out << ",\"effective_n\":";
  if (ledger.effective_n) out << *ledger.effective_n; else out << "null";
  out << ",\"citable\":";
  if (ledger.citable) out << (*ledger.citable ? "true" : "false"); else out << "null";
  out << ",\"reason_category\":";
  write_string_or_null(out, ledger.reason_category.has_value(),
                       ledger.reason_category.value_or(""));
  out << ",\"special_case\":";
  write_string_or_null(out, ledger.special_case.has_value(),
                       ledger.special_case.value_or(""));
  out << '}';
}

void write_comparison(std::ostream& out, const LedgerComparison& comparison) {
  out << '{';
  auto field = [&out](const char* name, bool value, bool comma) {
    out << '"' << name << "\":" << (value ? "true" : "false");
    if (comma) out << ',';
  };
  field("checked", comparison.checked, true);
  field("accepted_count_match", comparison.accepted_count_match, true);
  field("acceptance_rate_match", comparison.acceptance_rate_match, true);
  field("center_match", comparison.center_match, true);
  field("interval_low_match", comparison.interval_low_match, true);
  field("interval_high_match", comparison.interval_high_match, true);
  field("effective_n_match", comparison.effective_n_match, true);
  field("citable_match", comparison.citable_match, true);
  field("reason_match", comparison.reason_match, true);
  field("special_case_match", comparison.special_case_match, true);
  field("any_field_missing", comparison.any_field_missing, true);
  out << "\"acceptance_rate_absolute_error\":"
      << json_double(comparison.acceptance_rate_absolute_error);
  out << ",\"acceptance_rate_relative_error\":"
      << json_double(comparison.acceptance_rate_relative_error);
  out << ",\"center_absolute_error\":" << json_double(comparison.center_absolute_error);
  out << ",\"center_relative_error\":" << json_double(comparison.center_relative_error);
  out << ",\"interval_low_absolute_error\":"
      << json_double(comparison.interval_low_absolute_error);
  out << ",\"interval_low_relative_error\":"
      << json_double(comparison.interval_low_relative_error);
  out << ",\"interval_high_absolute_error\":"
      << json_double(comparison.interval_high_absolute_error);
  out << ",\"interval_high_relative_error\":"
      << json_double(comparison.interval_high_relative_error);
  out << '}';
}

void write_batch(std::ostream& out, const BatchDiagnostic& batch) {
  out << '{';
  out << "\"batch_id\":\"" << json_escape(batch.batch_id) << '"';
  out << ",\"subject_group\":\"" << json_escape(batch.subject_group) << '"';
  out << ",\"round\":" << batch.round;
  out << ",\"proposal_scale\":" << json_double(batch.proposal_scale);
  out << ",\"target_shape\":" << json_double(batch.target_shape);
  out << ",\"requested_samples\":" << batch.requested_samples;
  out << ",\"accepted_count\":" << batch.accepted_count;
  out << ",\"accepted_sample_count\":" << batch.accepted_sample_count;
  out << ",\"acceptance_rate\":" << json_double(batch.acceptance_rate);
  out << ",\"effective_n\":" << batch.effective_n;
  out << ',';
  write_summary_fields(out, batch.summary, batch.has_center, batch.has_interval);
  out << ",\"citable\":" << (batch.citable ? "true" : "false");
  out << ",\"requires_resample\":"
      << (batch.requires_resample ? "true" : "false");
  out << ",\"adjudication\":\""
      << (batch.citable ? "citable" : "not_citable") << '"';
  out << ",\"disposition\":\"" << json_escape(batch.disposition) << '"';
  out << ",\"reason_code\":";
  write_string_or_null(out, !batch.reason_code.empty(), batch.reason_code);
  out << ",\"reason_category\":";
  write_string_or_null(out, !batch.reason_code.empty(), batch.reason_code);
  out << ",\"reason_detail\":";
  write_string_or_null(out, !batch.reason_detail.empty(), batch.reason_detail);
  out << ",\"special_case\":";
  write_string_or_null(out, !batch.special_case.empty(), batch.special_case);
  out << ",\"special_conclusion\":";
  write_string_or_null(out, !batch.special_conclusion.empty(),
                       batch.special_conclusion);
  out << ",\"flags\":";
  write_flags(out, batch.flags);
  out << ",\"ledger\":";
  write_ledger(out, batch.ledger);
  out << ",\"comparison\":";
  write_comparison(out, batch.comparison);
  out << '}';
}

void write_group(std::ostream& out, const GroupSummary& group) {
  out << '{';
  out << "\"scope\":\"" << json_escape(group.scope) << '"';
  if (group.scope == "group") {
    out << ",\"subject_group\":\"" << json_escape(group.subject_group) << '"';
  } else {
    out << ",\"subject_group\":null";
  }
  out << ",\"batch_count\":" << group.batch_count;
  out << ",\"citable_batch_count\":" << group.citable_batch_count;
  out << ",\"non_citable_batch_count\":" << group.non_citable_batch_count;
  out << ",\"zero_accept_batch_count\":" << group.zero_accept_batch_count;
  out << ",\"single_accept_batch_count\":" << group.single_accept_batch_count;
  out << ",\"degenerate_batch_count\":" << group.degenerate_batch_count;
  out << ",\"endpoint_batch_count\":" << group.endpoint_batch_count;
  out << ",\"accepted_sample_count\":" << group.accepted_sample_count;
  out << ",\"included_sample_count\":" << group.included_sample_count;
  out << ",\"excluded_sample_count\":" << group.excluded_sample_count;
  out << ",\"effective_n\":" << group.effective_n;
  out << ',';
  write_summary_fields(out, group.summary, group.has_center,
                       group.summary.has_interval);
  out << ",\"direction\":" << group.direction;
  out << '}';
}

void write_queue_entry(std::ostream& out, const BatchDiagnostic& batch) {
  out << '{';
  out << "\"batch_id\":\"" << json_escape(batch.batch_id) << '"';
  out << ",\"subject_group\":\"" << json_escape(batch.subject_group) << '"';
  out << ",\"round\":" << batch.round;
  out << ",\"reason_category\":";
  write_string_or_null(out, !batch.reason_code.empty(), batch.reason_code);
  out << ",\"reason_detail\":";
  write_string_or_null(out, !batch.reason_detail.empty(), batch.reason_detail);
  out << ",\"special_case\":";
  write_string_or_null(out, !batch.special_case.empty(), batch.special_case);
  out << '}';
}

}  // namespace

std::string normalize_reason_code(std::string_view reason) {
  const std::string key = canonical_reason_key(reason);
  if (key.empty() || key == "none" || key == "ok" || key == "citable" ||
      key == "null") {
    return {};
  }
  static const std::unordered_map<std::string, std::string> aliases = {
      {"zero", "zero_accept"},
      {"zero_accept", "zero_accept"},
      {"zero_acceptance", "zero_accept"},
      {"zero_accepted", "zero_accept"},
      {"no_accept", "zero_accept"},
      {"no_accepted_samples", "zero_accept"},
      {"no_accepts", "zero_accept"},
      {"single", "single_accept"},
      {"one", "single_accept"},
      {"single_accept", "single_accept"},
      {"single_acceptance", "single_accept"},
      {"single_accepted_sample", "single_accept"},
      {"one_accepted_sample", "single_accept"},
      {"degenerate", "degenerate_values"},
      {"degenerate_values", "degenerate_values"},
      {"degenerate_constant", "degenerate_values"},
      {"constant", "degenerate_values"},
      {"constant_values", "degenerate_values"},
      {"all_equal", "degenerate_values"},
      {"narrow", "degenerate_values"},
      {"narrow_range", "degenerate_values"},
      {"insufficient", "insufficient_effective_samples"},
      {"insufficient_samples", "insufficient_effective_samples"},
      {"insufficient_n", "insufficient_effective_samples"},
      {"insufficient_effective_n", "insufficient_effective_samples"},
      {"low_effective_n", "insufficient_effective_samples"},
      {"low_n", "insufficient_effective_samples"},
      {"endpoint", "boundary_endpoint"},
      {"boundary", "boundary_endpoint"},
      {"boundary_endpoint", "boundary_endpoint"},
      {"out_of_domain", "invalid_domain"},
      {"invalid_domain", "invalid_domain"},
      {"invalid_value", "invalid_value"},
      {"non_finite", "invalid_value"},
      {"nan", "invalid_value"},
      {"inf", "invalid_value"},
  };
  const auto it = aliases.find(key);
  return it == aliases.end() ? key : it->second;
}

DiagnosticEngine::DiagnosticEngine(Policy policy, std::vector<LedgerEntry> ledger)
    : policy_(policy) {
  if (!(policy_.domain_min <= policy_.domain_max)) {
    throw std::invalid_argument("domain_min must not exceed domain_max");
  }
  if (!(policy_.confidence_level > 0.0 && policy_.confidence_level < 1.0)) {
    throw std::invalid_argument("confidence_level must be in (0,1)");
  }
  for (auto& entry : ledger) {
    if (entry.batch_id.empty()) continue;
    ledger_.insert_or_assign(entry.batch_id, std::move(entry));
  }
  metrics_.ledger_entries_total = ledger_.size();
  overall_.scope = "overall";
}

void DiagnosticEngine::add_batch(BatchRecord batch) {
  if (batch.batch_id.empty()) {
    throw std::invalid_argument("batch_id must not be empty");
  }
  if (seen_batch_ids_.count(batch.batch_id) != 0) {
    throw std::invalid_argument("duplicate batch_id: " + batch.batch_id);
  }
  seen_batch_ids_[batch.batch_id] = true;

  BatchDiagnostic diagnostic;
  diagnostic.batch_id = batch.batch_id;
  diagnostic.subject_group = batch.subject_group;
  diagnostic.round = batch.round;
  diagnostic.proposal_scale = batch.proposal_scale;
  diagnostic.target_shape = batch.target_shape;
  diagnostic.requested_samples = batch.requested_samples;
  diagnostic.accepted_count = batch.accepted_values.size();
  diagnostic.accepted_sample_count = batch.accepted_values.size();

  if (batch.declared_accepted_count &&
      *batch.declared_accepted_count != diagnostic.accepted_count) {
    diagnostic.flags.declared_count_mismatch = true;
  }

  const double domain_min = batch.domain_min.value_or(policy_.domain_min);
  const double domain_max = batch.domain_max.value_or(policy_.domain_max);
  const bool domain_valid = std::isfinite(domain_min) && std::isfinite(domain_max) &&
                            domain_min <= domain_max;

  for (const double value : batch.accepted_values) {
    diagnostic.finite_stats.add(value);
    if (!std::isfinite(value)) {
      diagnostic.flags.non_finite = true;
      continue;
    }
    if (!domain_valid || value < domain_min || value > domain_max) {
      diagnostic.flags.out_of_domain = true;
    }
    const double endpoint_scale = std::max(1.0, std::max(std::abs(domain_min),
                                                        std::abs(domain_max)));
    const double endpoint_tolerance = 1e-12 * endpoint_scale;
    if (std::abs(value - domain_min) <= endpoint_tolerance) {
      diagnostic.flags.endpoint_low = true;
    }
    if (std::abs(value - domain_max) <= endpoint_tolerance) {
      diagnostic.flags.endpoint_high = true;
    }
  }
  diagnostic.flags.endpoint_any =
      diagnostic.flags.endpoint_low || diagnostic.flags.endpoint_high;

  diagnostic.flags.zero_accept = diagnostic.accepted_count == 0;
  diagnostic.flags.single_accept = diagnostic.accepted_count == 1;
  diagnostic.flags.constant_values =
      diagnostic.finite_stats.count() >= 2 && diagnostic.finite_stats.range() == 0.0;
  const double range = diagnostic.finite_stats.range();
  const double degenerate_scale = std::max(
      1.0, std::max(std::abs(diagnostic.finite_stats.min()),
                    std::abs(diagnostic.finite_stats.max())));
  diagnostic.flags.narrow_range =
      diagnostic.finite_stats.count() >= 2 &&
      range <= policy_.degenerate_absolute_tolerance +
                   policy_.degenerate_relative_tolerance * degenerate_scale;
  diagnostic.flags.degenerate = diagnostic.flags.narrow_range;

  if (batch.requested_samples == 0) {
    diagnostic.acceptance_rate = 0.0;
  } else {
    diagnostic.acceptance_rate =
        static_cast<double>(diagnostic.accepted_count) /
        static_cast<double>(batch.requested_samples);
  }
  diagnostic.flags.low_acceptance_efficiency =
      diagnostic.accepted_count > 0 &&
      diagnostic.acceptance_rate < policy_.low_acceptance_rate_warning;

  // Clamping is only meaningful when every contributing value is finite and
  // belongs to the batch domain. Clamping a partly invalid batch can otherwise
  // produce a reversed interval (for example, a low endpoint above domain_max).
  const bool clamp_interval = policy_.clamp_interval_to_domain && domain_valid &&
                              !diagnostic.flags.out_of_domain &&
                              !diagnostic.flags.non_finite;
  const double summary_domain_min = domain_valid ? domain_min : policy_.domain_min;
  const double summary_domain_max = domain_valid ? domain_max : policy_.domain_max;
  diagnostic.summary = summarize(
      diagnostic.finite_stats, policy_.confidence_level,
      clamp_interval ? std::optional<double>(summary_domain_min) : std::nullopt,
      clamp_interval ? std::optional<double>(summary_domain_max) : std::nullopt);
  diagnostic.has_center = diagnostic.summary.n > 0;
  diagnostic.has_interval = diagnostic.summary.has_interval;
  diagnostic.flags.interval_low_clamped = diagnostic.summary.interval.low_clamped;
  diagnostic.flags.interval_high_clamped = diagnostic.summary.interval.high_clamped;
  diagnostic.effective_n = diagnostic.accepted_count;

  if (batch.requested_samples == 0) {
    diagnostic.reason_code = "invalid_requested_samples";
    diagnostic.reason_detail = "requested_samples must be positive";
  } else if (diagnostic.flags.non_finite) {
    diagnostic.reason_code = "invalid_value";
    diagnostic.reason_detail = "accepted_values contains a non-finite number";
  } else if (!domain_valid) {
    diagnostic.reason_code = "invalid_domain";
    diagnostic.reason_detail = "domain bounds are not finite or are reversed";
  } else if (diagnostic.flags.out_of_domain) {
    diagnostic.reason_code = "invalid_domain";
    diagnostic.reason_detail = "an accepted value lies outside the threshold domain";
  } else if (diagnostic.flags.zero_accept) {
    diagnostic.reason_code = "zero_accept";
    diagnostic.reason_detail = "no requested proposal was accepted";
  } else if (diagnostic.flags.single_accept) {
    diagnostic.reason_code = "single_accept";
    diagnostic.reason_detail = "exactly one accepted sample; spread is not estimable";
  } else if (diagnostic.flags.degenerate) {
    diagnostic.reason_code = "degenerate_values";
    diagnostic.reason_detail =
        "all accepted samples are constant or compressed into a numerically "
        "degenerate range";
  } else if (diagnostic.effective_n < policy_.min_citable_effective_n) {
    diagnostic.reason_code = "insufficient_effective_samples";
    diagnostic.reason_detail = "effective sample count is below the citation threshold";
  }

  if (diagnostic.reason_code.empty()) {
    diagnostic.citable = true;
    diagnostic.requires_resample = false;
    diagnostic.disposition = "citable";
    diagnostic.special_conclusion =
        "citable summary; interval uses the Student-t mean interval";
  } else {
    diagnostic.citable = false;
    diagnostic.requires_resample = true;
    diagnostic.disposition = "resample_required";
  }

  if (diagnostic.flags.zero_accept) {
    diagnostic.special_case = "zero_accept";
    diagnostic.special_conclusion =
        "ZERO_ACCEPT: no accepted threshold exists; center and interval are null "
        "and the batch is excluded from the primary estimate";
  } else if (diagnostic.flags.single_accept) {
    diagnostic.special_case = "single_accept";
    diagnostic.special_conclusion =
        "SINGLE_ACCEPT: one accepted threshold gives a point estimate only; the "
        "spread is not estimable and the batch is excluded from the primary estimate";
  } else if (diagnostic.flags.degenerate) {
    diagnostic.special_case = "degenerate_values";
    diagnostic.special_conclusion =
        "DEGENERATE_VALUES: accepted values are constant or numerically "
        "compressed; the interval is reported explicitly but is not citable";
  } else if (diagnostic.flags.endpoint_any) {
    diagnostic.special_case = "endpoint_boundary";
    diagnostic.special_conclusion =
        "ENDPOINT_BOUNDARY: accepted threshold includes a domain endpoint; the "
        "batch remains distinguishable even when its interval is clamped";
  } else if (!diagnostic.reason_code.empty()) {
    diagnostic.special_case = diagnostic.reason_code;
    diagnostic.special_conclusion = diagnostic.reason_detail;
  }

  auto ledger_it = ledger_.find(batch.batch_id);
  if (ledger_it != ledger_.end()) {
    diagnostic.ledger = ledger_it->second;
  } else {
    diagnostic.ledger.present = false;
    diagnostic.ledger.batch_id = batch.batch_id;
  }
  compare_with_ledger(diagnostic);
  aggregate(diagnostic);
  batches_.push_back(std::move(diagnostic));
}

void DiagnosticEngine::compare_with_ledger(BatchDiagnostic& batch) {
  ++metrics_.batches_total;
  if (batch.flags.zero_accept) ++metrics_.zero_accept_batches;
  if (batch.flags.single_accept) ++metrics_.single_accept_batches;
  if (batch.flags.degenerate) ++metrics_.degenerate_batches;
  if (batch.flags.endpoint_any) ++metrics_.endpoint_batches;
  if (!batch.citable) ++metrics_.non_citable_batches;
  if (batch.requires_resample) ++metrics_.resample_batches;
  if (!std::isfinite(batch.summary.center) ||
      (batch.has_interval &&
       (!std::isfinite(batch.summary.interval.low) ||
        !std::isfinite(batch.summary.interval.high)))) {
    ++metrics_.non_finite_metric_batches;
  }

  if (!batch.ledger.present) {
    if (metrics_.ledger_entries_total > 0) {
      ++metrics_.missing_ledger_batches;
      if (!batch.citable) ++metrics_.missing_required_non_citable_ledger_batches;
    }
    return;
  }

  metrics_.ledger_checked = true;
  auto& comparison = batch.comparison;
  comparison.checked = true;
  const auto& ledger = batch.ledger;

  if (ledger.accepted_count) {
    comparison.accepted_count_match = (*ledger.accepted_count == batch.accepted_count);
  } else {
    comparison.any_field_missing = true;
  }
  if (ledger.acceptance_rate) {
    comparison.acceptance_rate_match = nearly_equal(
        batch.acceptance_rate, ledger.acceptance_rate,
        policy_.rate_relative_tolerance, &comparison.acceptance_rate_absolute_error,
        &comparison.acceptance_rate_relative_error);
  } else {
    comparison.any_field_missing = true;
  }
  if (ledger.effective_n) {
    comparison.effective_n_match = (*ledger.effective_n == batch.effective_n);
  } else {
    comparison.any_field_missing = true;
  }
  if (ledger.citable) {
    comparison.citable_match = (*ledger.citable == batch.citable);
  } else {
    comparison.any_field_missing = true;
  }
  comparison.reason_match = reason_matches(batch.reason_code, ledger.reason_category);
  if (!ledger.reason_category) comparison.any_field_missing = true;

  if (ledger.special_case) {
    comparison.special_case_match =
        normalize_reason_code(*ledger.special_case) ==
            normalize_reason_code(batch.special_case) ||
        canonical_reason_key(*ledger.special_case) ==
            canonical_reason_key(batch.special_case);
  } else {
    comparison.any_field_missing = true;
  }

  if (batch.has_center && ledger.center) {
    comparison.center_match = nearly_equal(
        batch.summary.center, ledger.center, policy_.relative_tolerance,
        &comparison.center_absolute_error, &comparison.center_relative_error);
  } else if (!batch.has_center && ledger.center) {
    comparison.center_match = false;
  } else if (batch.has_center && !ledger.center) {
    comparison.any_field_missing = true;
  }

  if (batch.has_interval && ledger.interval_low) {
    comparison.interval_low_match = nearly_equal(
        batch.summary.interval.low, ledger.interval_low, policy_.relative_tolerance,
        &comparison.interval_low_absolute_error,
        &comparison.interval_low_relative_error);
  } else if (!batch.has_interval && ledger.interval_low) {
    comparison.interval_low_match = false;
  } else if (batch.has_interval && !ledger.interval_low) {
    comparison.any_field_missing = true;
  }
  if (batch.has_interval && ledger.interval_high) {
    comparison.interval_high_match = nearly_equal(
        batch.summary.interval.high, ledger.interval_high, policy_.relative_tolerance,
        &comparison.interval_high_absolute_error,
        &comparison.interval_high_relative_error);
  } else if (!batch.has_interval && ledger.interval_high) {
    comparison.interval_high_match = false;
  } else if (batch.has_interval && !ledger.interval_high) {
    comparison.any_field_missing = true;
  }

  if (!comparison.accepted_count_match) ++metrics_.accepted_count_mismatch_batches;
  if (!comparison.acceptance_rate_match)
    ++metrics_.acceptance_rate_mismatch_batches;
  if (!comparison.center_match) ++metrics_.center_mismatch_batches;
  if (!comparison.interval_low_match || !comparison.interval_high_match) {
    ++metrics_.interval_mismatch_batches;
  }
  if (!comparison.effective_n_match) ++metrics_.effective_n_mismatch_batches;
  if (!comparison.citable_match) ++metrics_.citable_decision_flip_batches;
  if (!comparison.reason_match) ++metrics_.reason_category_mismatch_batches;
  if (!comparison.special_case_match) ++metrics_.special_case_mismatch_batches;
}

void DiagnosticEngine::aggregate(BatchDiagnostic& batch) {
  auto& group = groups_[batch.subject_group];
  if (group.scope.empty()) {
    group.scope = "group";
    group.subject_group = batch.subject_group;
  }
  auto add_to_group = [&batch](GroupSummary& target) {
    ++target.batch_count;
    target.accepted_sample_count += batch.accepted_count;
    if (batch.citable) {
      ++target.citable_batch_count;
      target.included_sample_count += batch.finite_stats.count();
      target.included_stats.merge(batch.finite_stats);
    } else {
      ++target.non_citable_batch_count;
      target.excluded_sample_count += batch.accepted_count;
    }
    if (batch.flags.zero_accept) ++target.zero_accept_batch_count;
    if (batch.flags.single_accept) ++target.single_accept_batch_count;
    if (batch.flags.degenerate) ++target.degenerate_batch_count;
    if (batch.flags.endpoint_any) ++target.endpoint_batch_count;
  };
  add_to_group(group);
  add_to_group(overall_);
}

DiagnosticReport DiagnosticEngine::finish() {
  DiagnosticReport report;
  report.policy = policy_;
  report.batches = std::move(batches_);

  if (!ledger_.empty()) {
    for (const auto& [batch_id, ledger] : ledger_) {
      if (seen_batch_ids_.count(batch_id) == 0) ++metrics_.extra_ledger_batches;
    }
  }

  auto populate_summary = [this](GroupSummary& group) {
    group.effective_n = group.included_sample_count;
    group.summary = summarize(group.included_stats, policy_.confidence_level,
                              std::optional<double>(policy_.domain_min),
                              std::optional<double>(policy_.domain_max));
    group.has_center = group.summary.n > 0;
  };

  report.groups.reserve(groups_.size());
  for (auto& [name, group] : groups_) {
    (void)name;
    populate_summary(group);
    report.groups.push_back(std::move(group));
  }
  std::sort(report.groups.begin(), report.groups.end(),
            [](const GroupSummary& left, const GroupSummary& right) {
              return left.subject_group < right.subject_group;
            });

  populate_summary(overall_);
  const bool overall_has_center = overall_.has_center;
  for (auto& group : report.groups) {
    if (!group.has_center || !overall_has_center) {
      group.direction = 0;
      continue;
    }
    const double delta = group.summary.center - overall_.summary.center;
    const double scale = std::max(1.0, std::abs(overall_.summary.center));
    group.direction = delta > 1e-12 * scale ? 1 : (delta < -1e-12 * scale ? -1 : 0);
  }
  report.overall = std::move(overall_);

  metrics_.ledger_checked = metrics_.ledger_entries_total > 0;
  metrics_.all_ledger_checks_pass =
      !metrics_.ledger_checked ||
      (metrics_.accepted_count_mismatch_batches == 0 &&
       metrics_.acceptance_rate_mismatch_batches == 0 &&
       metrics_.center_mismatch_batches == 0 &&
       metrics_.interval_mismatch_batches == 0 &&
       metrics_.effective_n_mismatch_batches == 0 &&
       metrics_.citable_decision_flip_batches == 0 &&
       metrics_.reason_category_mismatch_batches == 0 &&
       metrics_.special_case_mismatch_batches == 0 &&
       metrics_.missing_ledger_batches == 0 &&
       metrics_.missing_required_non_citable_ledger_batches == 0);
  metrics_.all_internal_checks_pass =
      metrics_.non_finite_metric_batches == 0 &&
      metrics_.non_citable_samples_in_primary_estimate == 0;
  report.summary = metrics_;
  return report;
}

DiagnosticReport diagnose_batches(const std::vector<BatchRecord>& batches,
                                  const Policy& policy,
                                  const std::vector<LedgerEntry>& ledger) {
  DiagnosticEngine engine(policy, ledger);
  for (const auto& batch : batches) engine.add_batch(batch);
  return engine.finish();
}

std::string report_to_json(const DiagnosticReport& report, bool pretty) {
  std::ostringstream out;
  out.precision(17);
  const char* space = pretty ? " " : "";
  const char* newline = pretty ? "\n" : "";
  (void)space;
  (void)newline;

  out << '{';
  out << "\"schema_version\":\"1.0\"";
  out << ",\"status\":\""
      << ((report.summary.all_internal_checks_pass &&
           report.summary.all_ledger_checks_pass)
              ? "ok"
              : "attention")
      << '"';
  out << ",\"policy\":{";
  out << "\"domain_min\":" << json_double(report.policy.domain_min);
  out << ",\"domain_max\":" << json_double(report.policy.domain_max);
  out << ",\"confidence_level\":" << json_double(report.policy.confidence_level);
  out << ",\"min_citable_effective_n\":"
      << report.policy.min_citable_effective_n;
  out << ",\"degenerate_absolute_tolerance\":"
      << json_double(report.policy.degenerate_absolute_tolerance);
  out << ",\"degenerate_relative_tolerance\":"
      << json_double(report.policy.degenerate_relative_tolerance);
  out << ",\"low_acceptance_rate_warning\":"
      << json_double(report.policy.low_acceptance_rate_warning);
  out << ",\"clamp_interval_to_domain\":"
      << (report.policy.clamp_interval_to_domain ? "true" : "false");
  out << ",\"relative_tolerance\":" << json_double(report.policy.relative_tolerance);
  out << ",\"rate_relative_tolerance\":"
      << json_double(report.policy.rate_relative_tolerance);
  out << '}';
  out << ",\"method\":\"Student-t confidence interval of the accepted-threshold "
         "mean; effective_n is the accepted sample count; zero/single/degenerate "
         "batches are explicitly non-citable and excluded from pooled estimates\"";

  out << ",\"summary\":{";
  const auto& summary = report.summary;
  auto uint_field = [&out](const char* name, std::uint64_t value, bool comma) {
    out << '"' << name << "\":" << value;
    if (comma) out << ',';
  };
  uint_field("batches_total", summary.batches_total, true);
  uint_field("ledger_entries_total", summary.ledger_entries_total, true);
  uint_field("accepted_count_mismatch_batches",
             summary.accepted_count_mismatch_batches, true);
  uint_field("acceptance_rate_mismatch_batches",
             summary.acceptance_rate_mismatch_batches, true);
  uint_field("center_mismatch_batches", summary.center_mismatch_batches, true);
  uint_field("interval_mismatch_batches", summary.interval_mismatch_batches, true);
  uint_field("effective_n_mismatch_batches", summary.effective_n_mismatch_batches,
             true);
  uint_field("citable_decision_flip_batches",
             summary.citable_decision_flip_batches, true);
  uint_field("reason_category_mismatch_batches",
             summary.reason_category_mismatch_batches, true);
  uint_field("special_case_mismatch_batches", summary.special_case_mismatch_batches,
             true);
  uint_field("missing_ledger_batches", summary.missing_ledger_batches, true);
  uint_field("missing_required_non_citable_ledger_batches",
             summary.missing_required_non_citable_ledger_batches, true);
  uint_field("extra_ledger_batches", summary.extra_ledger_batches, true);
  uint_field("zero_accept_batches", summary.zero_accept_batches, true);
  uint_field("single_accept_batches", summary.single_accept_batches, true);
  uint_field("degenerate_batches", summary.degenerate_batches, true);
  uint_field("endpoint_batches", summary.endpoint_batches, true);
  uint_field("non_citable_batches", summary.non_citable_batches, true);
  uint_field("resample_batches", summary.resample_batches, true);
  uint_field("non_finite_metric_batches", summary.non_finite_metric_batches, true);
  uint_field("non_citable_samples_in_primary_estimate",
             summary.non_citable_samples_in_primary_estimate, true);
  out << "\"ledger_checked\":" << (summary.ledger_checked ? "true" : "false");
  out << ",\"all_ledger_checks_pass\":"
      << (summary.all_ledger_checks_pass ? "true" : "false");
  out << ",\"all_internal_checks_pass\":"
      << (summary.all_internal_checks_pass ? "true" : "false");
  out << ",\"all_checks_pass\":"
      << ((summary.all_ledger_checks_pass && summary.all_internal_checks_pass)
              ? "true"
              : "false");
  out << '}';

  out << ",\"overall_estimate\":";
  write_group(out, report.overall);
  out << ",\"groups\":[";
  for (std::size_t i = 0; i < report.groups.size(); ++i) {
    if (i) out << ',';
    write_group(out, report.groups[i]);
  }
  out << ']';

  out << ",\"batches\":[";
  for (std::size_t i = 0; i < report.batches.size(); ++i) {
    if (i) out << ',';
    write_batch(out, report.batches[i]);
  }
  out << ']';

  out << ",\"non_citable_batches\":[";
  bool first = true;
  for (const auto& batch : report.batches) {
    if (batch.citable) continue;
    if (!first) out << ',';
    first = false;
    write_queue_entry(out, batch);
  }
  out << ']';

  out << ",\"resample_queue\":[";
  first = true;
  for (const auto& batch : report.batches) {
    if (!batch.requires_resample) continue;
    if (!first) out << ',';
    first = false;
    write_queue_entry(out, batch);
  }
  out << ']';
  out << '}';
  return out.str();
}

}  // namespace rsdiag
