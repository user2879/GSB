#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pigment::json { class Value; }

namespace pigment::core {

struct Record {
  std::string sample_id;
  std::vector<double> probs;
  int label = -1;
  double weight = 0.0;
  bool weight_present = false;
};

struct BatchInput {
  std::string batch_id;
  int order = 0;
  std::string source_file;
  std::vector<std::string> categories;
  std::vector<Record> records;
  double metadata_weight_scale = 1.0;
};

struct Options {
  double weight_scale = 1.0;
  double interval_z = 1.959963984540054;
  long double tiny_weight_sum = 1e-6L;
  bool strict_probability_range = false;
  std::unordered_set<std::string>* seen_sample_ids = nullptr;
};

struct ReferenceData {
  const json::Value* root = nullptr;
};

struct CategoryResult {
  int index = 0;
  std::string name;
  long long support_count = 0;
  bool evaluable = false;
  std::string reason;
  long double brier = 0.0L;
  long double calibration_bias = 0.0L;
  long double interval_low = 0.0L;
  long double interval_high = 0.0L;
  long double class_weight = 0.0L;
  long double class_conditional_score = 0.0L;
};

struct MergeResult {
  int a = 0;
  int b = 0;
  std::string a_name;
  std::string b_name;
  long long support_a = 0;
  long long support_b = 0;
  long double class_weight_a = 0.0L;
  long double class_weight_b = 0.0L;
  long double pair_score_a = 0.0L;
  long double pair_score_b = 0.0L;
  long double merged_pair_quality = 0.0L;
  long double weighted_bound_low = 0.0L;
  long double bound_high = 1.0L;
  bool bound_available = true;
  bool within_bounds = true;
  bool violation = false;
  long double merged_brier = 0.0L;
  long double merged_quality = 0.0L;
  std::vector<int> unchanged_indices;
};

struct BatchResult {
  std::string batch_id;
  int order = 0;
  std::string source_file;
  int category_count = 0;
  std::vector<std::string> categories;

  long long record_count = 0;
  long long effective_sample_count = 0;
  long long duplicate_entry_count = 0;
  long long exact_duplicate_entry_count = 0;
  long long cross_batch_repeated_record_count = 0;
  long long cross_batch_repeated_unique_id_count = 0;

  long long positive_weight_record_count = 0;
  long long zero_weight_record_count = 0;
  long long extreme_probability_records = 0;
  bool probability_constant = false;
  std::string discrimination = "discriminable";

  long double weight_scale_applied = 1.0L;
  long double weight_sum = 0.0L;
  bool weight_sum_finite = true;
  bool batch_evaluable = false;
  std::string status = "undeterminable";
  std::vector<std::string> reasons;
  std::string error;

  long double brier_score = 0.0L;
  long double quality_score = 0.0L;

  std::vector<CategoryResult> category_results;
  std::vector<MergeResult> merges;
};

struct CorpusStats {
  long long batch_count = 0;
  long long record_count = 0;
  long long effective_sample_count = 0;
  long long duplicate_entry_count = 0;
  long long exact_duplicate_entry_count = 0;
  long long cross_batch_repeated_record_count = 0;
  long long cross_batch_repeated_unique_id_count = 0;
  long long unique_sample_id_total = 0;
  std::map<std::string, long long> status_counts;
};

struct ReferenceCheck {
  bool enabled = false;
  long long checked_batches = 0;
  long long matched_batches = 0;
  long long mismatch_batches = 0;
  long double max_abs_score_error = 0.0L;
  long double max_abs_quality_error = 0.0L;
  long double max_abs_calibration_error = 0.0L;
  long double max_abs_interval_error = 0.0L;
  long double max_abs_category_brier_error = 0.0L;
  long double max_abs_merge_error = 0.0L;
  std::vector<std::string> mismatches;
};

struct ManualReviewCheck {
  bool enabled = false;
  long long checked = 0;
  long long matched = 0;
  std::vector<std::string> mismatches;
};

BatchResult evaluateBatch(const BatchInput& input, const Options& options);

std::string serializeResultJson(
    const std::vector<BatchResult>& batches,
    const CorpusStats& stats,
    const ReferenceCheck& ref_check,
    const ManualReviewCheck& review_check,
    double elapsed_seconds,
    long long peak_rss_kib,
    const std::string& input_path,
    const std::string& output_path,
    const std::string& reference_path,
    const std::string& manual_review_path,
    long double weight_scale);

bool writeTextFile(const std::string& path, const std::string& text);
std::string readTextFile(const std::string& path);
std::vector<std::string> discoverBatchFiles(const std::string& input_path);

BatchInput parseBatchJsonText(const std::string& text, const std::string& source);
void forEachBatchInput(const std::string& input_path,
                        const std::function<void(BatchInput&)>& emit);
std::vector<BatchInput> loadBatchInputs(const std::string& input_path);

} // namespace pigment::core
