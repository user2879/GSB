#include "seedlab/metrics.hpp"

#include <algorithm>
#include <cmath>

namespace seedlab {

double kendall_tau_b(const std::vector<BatchResult>& results) {
  std::vector<const BatchResult*> compared;
  for (const BatchResult& result : results) {
    if (result.has_reference && std::isfinite(result.reference) &&
        std::isfinite(result.estimate)) {
      compared.push_back(&result);
    }
  }
  const std::size_t count = compared.size();
  if (count < 2) return 1.0;

  long long concordant = 0;
  long long discordant = 0;
  long long tie_estimate = 0;
  long long tie_reference = 0;
  for (std::size_t i = 0; i < count; ++i) {
    for (std::size_t j = i + 1; j < count; ++j) {
      const double x_delta = compared[i]->estimate - compared[j]->estimate;
      const double y_delta = compared[i]->reference - compared[j]->reference;
      const bool x_tie = x_delta == 0.0;
      const bool y_tie = y_delta == 0.0;
      if (x_tie && y_tie) continue;
      if (x_tie) {
        ++tie_estimate;
        continue;
      }
      if (y_tie) {
        ++tie_reference;
        continue;
      }
      if ((x_delta > 0.0 && y_delta > 0.0) || (x_delta < 0.0 && y_delta < 0.0)) {
        ++concordant;
      } else {
        ++discordant;
      }
    }
  }

  const double pairs = static_cast<double>(count) * static_cast<double>(count - 1) * 0.5;
  const double denominator =
      std::sqrt((pairs + static_cast<double>(tie_estimate)) *
                (pairs + static_cast<double>(tie_reference)));
  if (denominator == 0.0) return 1.0;
  return static_cast<double>(concordant - discordant) / denominator;
}

EvaluationReport evaluate_against_references(std::vector<BatchResult>& results) {
  EvaluationReport report;
  double absolute_error_sum = 0.0;
  for (BatchResult& result : results) {
    if (!result.has_reference || !std::isfinite(result.reference)) continue;
    ++report.compared_batches;
    absolute_error_sum += result.abs_error;
    if (result.covered) ++report.covered_count;
  }
  if (report.compared_batches > 0) {
    report.mae = absolute_error_sum / static_cast<double>(report.compared_batches);
    report.coverage =
        static_cast<double>(report.covered_count) / static_cast<double>(report.compared_batches);
  }
  report.kendall_tau_b = kendall_tau_b(results);
  return report;
}

}  // namespace seedlab
