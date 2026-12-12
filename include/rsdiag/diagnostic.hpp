#pragma once

#include "rsdiag/json.hpp"
#include "rsdiag/stats.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rsdiag {

struct Policy {
  double domain_min = 0.0;
  double domain_max = 120.0;
  double confidence_level = 0.95;
  std::uint64_t min_citable_effective_n = 20;
  double degenerate_absolute_tolerance = 1e-12;
  double degenerate_relative_tolerance = 1e-9;
  double low_acceptance_rate_warning = 1e-4;
  bool clamp_interval_to_domain = true;
  double relative_tolerance = 1e-6;
  double rate_relative_tolerance = 1e-9;
};

struct BatchRecord {
  std::string batch_id;
  std::string subject_group;
  std::int64_t round = 0;
  double proposal_scale = 1.0;
  double target_shape = 1.0;
  std::uint64_t requested_samples = 0;
  std::vector<double> accepted_values;
  std::optional<std::uint64_t> declared_accepted_count;
  std::optional<double> domain_min;
  std::optional<double> domain_max;
  std::optional<std::string> accepted_values_file;
};

struct LedgerEntry {
  bool present = false;
  std::string batch_id;
  std::string subject_group;
  std::optional<std::int64_t> round;
  std::optional<std::uint64_t> accepted_count;
  std::optional<double> acceptance_rate;
  std::optional<double> center;
  std::optional<double> interval_low;
  std::optional<double> interval_high;
  std::optional<std::uint64_t> effective_n;
  std::optional<bool> citable;
  std::optional<std::string> reason_category;
  std::optional<std::string> special_case;
  std::optional<double> group_center;
  std::optional<double> overall_center;
};

struct BatchFlags {
  bool zero_accept = false;
  bool single_accept = false;
  bool constant_values = false;
  bool narrow_range = false;
  bool degenerate = false;
  bool endpoint_low = false;
  bool endpoint_high = false;
  bool endpoint_any = false;
  bool out_of_domain = false;
  bool non_finite = false;
  bool declared_count_mismatch = false;
  bool low_acceptance_efficiency = false;
  bool interval_low_clamped = false;
  bool interval_high_clamped = false;
};

struct LedgerComparison {
  bool checked = false;
  bool accepted_count_match = true;
  bool acceptance_rate_match = true;
  bool center_match = true;
  bool interval_low_match = true;
  bool interval_high_match = true;
  bool effective_n_match = true;
  bool citable_match = true;
  bool reason_match = true;
  bool special_case_match = true;
  bool any_field_missing = false;
  double acceptance_rate_absolute_error = 0.0;
  double acceptance_rate_relative_error = 0.0;
  double center_absolute_error = 0.0;
  double center_relative_error = 0.0;
  double interval_low_absolute_error = 0.0;
  double interval_low_relative_error = 0.0;
  double interval_high_absolute_error = 0.0;
  double interval_high_relative_error = 0.0;
};

struct BatchDiagnostic {
  std::string batch_id;
  std::string subject_group;
  std::int64_t round = 0;
  double proposal_scale = 1.0;
  double target_shape = 1.0;
  std::uint64_t requested_samples = 0;
  std::uint64_t accepted_count = 0;
  std::uint64_t accepted_sample_count = 0;
  double acceptance_rate = 0.0;
  std::uint64_t effective_n = 0;
  Summary summary;
  bool has_center = false;
  bool has_interval = false;
  bool citable = false;
  bool requires_resample = false;
  std::string disposition;
  std::string reason_code;
  std::string reason_detail;
  std::string special_case;
  std::string special_conclusion;
  BatchFlags flags;
  LedgerEntry ledger;
  LedgerComparison comparison;
  RunningStats finite_stats;
};

struct GroupSummary {
  std::string scope;
  std::string subject_group;
  std::uint64_t batch_count = 0;
  std::uint64_t citable_batch_count = 0;
  std::uint64_t non_citable_batch_count = 0;
  std::uint64_t zero_accept_batch_count = 0;
  std::uint64_t single_accept_batch_count = 0;
  std::uint64_t degenerate_batch_count = 0;
  std::uint64_t endpoint_batch_count = 0;
  std::uint64_t accepted_sample_count = 0;
  std::uint64_t included_sample_count = 0;
  std::uint64_t excluded_sample_count = 0;
  std::uint64_t effective_n = 0;
  Summary summary;
  bool has_center = false;
  int direction = 0;
  RunningStats included_stats;
};

struct ReportSummary {
  std::uint64_t batches_total = 0;
  std::uint64_t ledger_entries_total = 0;
  std::uint64_t accepted_count_mismatch_batches = 0;
  std::uint64_t acceptance_rate_mismatch_batches = 0;
  std::uint64_t center_mismatch_batches = 0;
  std::uint64_t interval_mismatch_batches = 0;
  std::uint64_t effective_n_mismatch_batches = 0;
  std::uint64_t citable_decision_flip_batches = 0;
  std::uint64_t reason_category_mismatch_batches = 0;
  std::uint64_t special_case_mismatch_batches = 0;
  std::uint64_t missing_ledger_batches = 0;
  std::uint64_t missing_required_non_citable_ledger_batches = 0;
  std::uint64_t extra_ledger_batches = 0;
  std::uint64_t zero_accept_batches = 0;
  std::uint64_t single_accept_batches = 0;
  std::uint64_t degenerate_batches = 0;
  std::uint64_t endpoint_batches = 0;
  std::uint64_t non_citable_batches = 0;
  std::uint64_t resample_batches = 0;
  std::uint64_t non_finite_metric_batches = 0;
  std::uint64_t non_citable_samples_in_primary_estimate = 0;
  bool ledger_checked = false;
  bool all_ledger_checks_pass = false;
  bool all_internal_checks_pass = true;
};

struct DiagnosticReport {
  Policy policy;
  std::vector<BatchDiagnostic> batches;
  std::vector<GroupSummary> groups;
  GroupSummary overall;
  ReportSummary summary;
};

std::string normalize_reason_code(std::string_view reason);

class DiagnosticEngine {
 public:
  DiagnosticEngine(Policy policy, std::vector<LedgerEntry> ledger = {});

  void add_batch(BatchRecord batch);
  DiagnosticReport finish();

 private:
  void compare_with_ledger(BatchDiagnostic& batch);
  void aggregate(BatchDiagnostic& batch);

  Policy policy_;
  std::unordered_map<std::string, LedgerEntry> ledger_;
  std::unordered_map<std::string, bool> seen_batch_ids_;
  ReportSummary metrics_;
  std::vector<BatchDiagnostic> batches_;
  std::unordered_map<std::string, GroupSummary> groups_;
  GroupSummary overall_;
};

DiagnosticReport diagnose_batches(const std::vector<BatchRecord>& batches,
                                  const Policy& policy,
                                  const std::vector<LedgerEntry>& ledger = {});

std::string report_to_json(const DiagnosticReport& report, bool pretty = true);

}  // namespace rsdiag

