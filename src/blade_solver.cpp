#include "blade_solver.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace blade {

namespace {

constexpr double kResidualLimit = 1.0e-10;
constexpr double kRefinementTarget = 1.0e-13;
constexpr int kMaxRefinement = 4;

struct ResidualMetrics {
  double absolute_weighted = 0.0;
  double relative = 0.0;
  double denominator = 0.0;
};

bool finiteVector(const std::vector<double>& values) {
  for (double value : values) {
    if (!std::isfinite(value)) return false;
  }
  return true;
}

double rowWeight(const ModelInput& model, std::uint32_t i) {
  if (model.weight_kind == 1 && model.weights.size() == model.node_count) {
    return model.weights[i];
  }
  return 1.0;
}

// Straight double-precision row residual, matching an independent float64
// band matvec check closely enough (rounding differences are ~eps).
ResidualMetrics residualMetricsDouble(const ModelInput& model,
                                       const std::vector<double>& x) {
  const std::uint32_t n = model.node_count;
  const std::uint32_t stride = model.coefficient_stride;
  const int half = static_cast<int>(model.half_width);

  double weighted_square = 0.0;
  double rhs_square = 0.0;
  double weighted_rhs_square = 0.0;

  for (std::uint32_t i = 0; i < n; ++i) {
    double residual = model.rhs[i];
    const std::size_t row_base = static_cast<std::size_t>(i) * stride;
    for (int k = 0; k < static_cast<int>(stride); ++k) {
      const int j = static_cast<int>(i) - half + k;
      if (j < 0 || j >= static_cast<int>(n)) continue;
      residual = std::fma(-model.coefficients[row_base + static_cast<std::size_t>(k)],
                          x[static_cast<std::size_t>(j)], residual);
    }
    const double weight = rowWeight(model, i);
    const double weighted_residual = weight * residual;
    weighted_square += weighted_residual * weighted_residual;
    rhs_square += model.rhs[i] * model.rhs[i];
    const double weighted_rhs = weight * model.rhs[i];
    weighted_rhs_square += weighted_rhs * weighted_rhs;
  }

  const double absolute_weighted = std::sqrt(weighted_square);
  double denominator = model.weighted_baseline;
  if (!std::isfinite(denominator) || denominator <= 0.0) {
    if (model.weight_kind == 1 && model.weights.size() == n) {
      denominator = std::sqrt(weighted_rhs_square);
    } else {
      denominator = std::sqrt(rhs_square);
    }
  }
  if (!std::isfinite(denominator) || denominator <= 0.0) {
    denominator = std::numeric_limits<double>::min();
  }
  return {absolute_weighted, absolute_weighted / denominator, denominator};
}

// Extended-precision residual vector used to drive iterative refinement.
void residualVectorExtended(const ModelInput& model,
                            const std::vector<double>& x,
                            std::vector<double>& residual) {
  const std::uint32_t n = model.node_count;
  const std::uint32_t stride = model.coefficient_stride;
  const int half = static_cast<int>(model.half_width);
  residual.resize(n);
  for (std::uint32_t i = 0; i < n; ++i) {
    long double value = static_cast<long double>(model.rhs[i]);
    const std::size_t row_base = static_cast<std::size_t>(i) * stride;
    for (int k = 0; k < static_cast<int>(stride); ++k) {
      const int j = static_cast<int>(i) - half + k;
      if (j < 0 || j >= static_cast<int>(n)) continue;
      value -= static_cast<long double>(model.coefficients[row_base + k]) *
               static_cast<long double>(x[static_cast<std::size_t>(j)]);
    }
    residual[i] = static_cast<double>(value);
  }
}

struct FactorMetrics {
  double scale = 0.0;
  double minimum_diagonal_row_ratio = 1.0;
  double minimum_pivot_scale_ratio = 1.0;
  bool exact_singular = false;
};

// Banded Gaussian elimination with partial pivoting.
//
// Each work row has fixed width W = 5*p+4 slots.  Slot 0 of work row position
// i corresponds to global column row_start[i]; the mapping travels with the
// row data when pivot rows are swapped.  The generous window covers all
// fill-in produced by pivoting inside the p-wide band.
bool factorAndSolve(const ModelInput& model,
                    const std::vector<double>& rhs_input,
                    std::vector<double>& x,
                    std::vector<double>& work,
                    std::vector<int>& row_start,
                    std::vector<double>& transformed_rhs,
                    FactorMetrics& metrics,
                    std::string& reason) {
  const std::uint32_t n = model.node_count;
  const int p = static_cast<int>(model.half_width);
  const std::uint32_t stride = model.coefficient_stride;
  const int window = 5 * p + 4;

  metrics = FactorMetrics{};
  for (double value : model.coefficients) {
    metrics.scale = std::max(metrics.scale, std::abs(value));
  }
  if (metrics.scale == 0.0 || !std::isfinite(metrics.scale)) {
    metrics.exact_singular = true;
    reason = "band matrix has no finite nonzero coefficient scale";
    return false;
  }

  for (std::uint32_t i = 0; i < n; ++i) {
    double row_square = 0.0;
    double diagonal = 0.0;
    const std::size_t row_base = static_cast<std::size_t>(i) * stride;
    for (int k = 0; k < static_cast<int>(stride); ++k) {
      const double value = model.coefficients[row_base + k];
      row_square += value * value;
      if (k == p) diagonal = value;
    }
    const double row_norm = std::sqrt(row_square);
    const double ratio = row_norm > 0.0 ? std::abs(diagonal) / row_norm : 0.0;
    metrics.minimum_diagonal_row_ratio =
        std::min(metrics.minimum_diagonal_row_ratio, ratio);
  }

  const std::size_t work_size = static_cast<std::size_t>(n) * window;
  work.assign(work_size, 0.0);
  row_start.resize(n);
  transformed_rhs = rhs_input;

  for (std::uint32_t i = 0; i < n; ++i) {
    row_start[i] = static_cast<int>(i) - p;
    const std::size_t src = static_cast<std::size_t>(i) * stride;
    const std::size_t dst = static_cast<std::size_t>(i) * window;
    for (int k = 0; k < static_cast<int>(stride); ++k) {
      const int global_column = static_cast<int>(i) - p + k;
      if (global_column < 0 || global_column >= static_cast<int>(n)) continue;
      work[dst + static_cast<std::size_t>(k)] = model.coefficients[src + k];
    }
  }

  for (int i = 0; i < static_cast<int>(n); ++i) {
    const int initial_pivot_slot = i - row_start[i];
    if (initial_pivot_slot < 0 || initial_pivot_slot >= window) {
      reason = "pivot column is outside band work window";
      return false;
    }

    int pivot_row = i;
    double pivot = work[static_cast<std::size_t>(i) * window + initial_pivot_slot];
    double best_abs = std::abs(pivot);
    const int candidate_end = std::min<int>(static_cast<int>(n) - 1, i + p);
    for (int q = i + 1; q <= candidate_end; ++q) {
      const int slot = i - row_start[q];
      if (slot < 0 || slot >= window) continue;
      const double value = work[static_cast<std::size_t>(q) * window + slot];
      if (std::abs(value) > best_abs) {
        best_abs = std::abs(value);
        pivot = value;
        pivot_row = q;
      }
    }

    const double pivot_ratio = best_abs / metrics.scale;
    metrics.minimum_pivot_scale_ratio =
        std::min(metrics.minimum_pivot_scale_ratio, pivot_ratio);

    if (best_abs <= metrics.scale * 1.0e-18 || !std::isfinite(best_abs)) {
      metrics.exact_singular = true;
      reason = "zero or non-finite band pivot inside the bandwidth";
      return false;
    }

    if (pivot_row != i) {
      const std::size_t row_i = static_cast<std::size_t>(i) * window;
      const std::size_t row_q = static_cast<std::size_t>(pivot_row) * window;
      for (int k = 0; k < window; ++k) {
        std::swap(work[row_i + k], work[row_q + k]);
      }
      std::swap(transformed_rhs[i], transformed_rhs[pivot_row]);
      std::swap(row_start[i], row_start[pivot_row]);
    }

    const int current_pivot_slot = i - row_start[i];
    pivot = work[static_cast<std::size_t>(i) * window + current_pivot_slot];

    const int elimination_end = std::min<int>(static_cast<int>(n) - 1, i + p);
    for (int q = i + 1; q <= elimination_end; ++q) {
      const int column_slot = i - row_start[q];
      if (column_slot < 0 || column_slot >= window) continue;
      const std::size_t row_q_base = static_cast<std::size_t>(q) * window;
      const double column_value = work[row_q_base + column_slot];
      if (column_value == 0.0) continue;

      const double factor = column_value / pivot;
      work[row_q_base + column_slot] = factor;
      transformed_rhs[q] = std::fma(-factor, transformed_rhs[i], transformed_rhs[q]);

      const int column_end = std::min<int>(static_cast<int>(n) - 1, i + 2 * p);
      for (int j = i + 1; j <= column_end; ++j) {
        const int pivot_column_slot = j - row_start[i];
        const int target_column_slot = j - row_start[q];
        if (pivot_column_slot < 0 || pivot_column_slot >= window ||
            target_column_slot < 0 || target_column_slot >= window) {
          continue;
        }
        const double pivot_entry =
            work[static_cast<std::size_t>(i) * window + pivot_column_slot];
        if (pivot_entry == 0.0) continue;
        double& target_entry = work[row_q_base + target_column_slot];
        target_entry = std::fma(-factor, pivot_entry, target_entry);
      }
    }
  }

  x.assign(n, 0.0);
  for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
    double sum = transformed_rhs[i];
    const int column_end = std::min<int>(static_cast<int>(n) - 1, i + 2 * p);
    const std::size_t row_base = static_cast<std::size_t>(i) * window;
    for (int j = i + 1; j <= column_end; ++j) {
      const int slot = j - row_start[i];
      if (slot < 0 || slot >= window) continue;
      sum = std::fma(-work[row_base + slot], x[static_cast<std::size_t>(j)], sum);
    }
    const int diagonal_slot = i - row_start[i];
    const double diagonal = work[row_base + diagonal_slot];
    if (diagonal == 0.0) {
      metrics.exact_singular = true;
      reason = "zero diagonal during band back substitution";
      return false;
    }
    x[i] = sum / diagonal;
    if (!std::isfinite(x[i])) {
      reason = "non-finite displacement during back substitution";
      return false;
    }
  }
  return true;
}

SolveResult buildFailure(const ModelInput& model, const FactorMetrics& metrics,
                         SolveStatus status, const std::string& reason) {
  SolveResult result;
  result.status = status;
  result.reason = reason;
  result.matrix_scale = metrics.scale;
  result.minimum_diagonal_row_ratio = metrics.minimum_diagonal_row_ratio;
  result.minimum_pivot_scale_ratio = metrics.minimum_pivot_scale_ratio;
  (void)model;
  return result;
}

// Fast deterministic no-pivot banded LU.  The centered row-major layout is
// preserved in place: at pivot i only rows i+1..i+p are eliminated and the
// updated block stays inside columns i+1..i+p, so no fill leaves the band.
// The path is accepted only when pivots stay healthy and the original-operator
// weighted residual is tight; any doubt returns false and the caller runs the
// full partial-pivot GEPP + refinement path.
bool fastBandSolve(const ModelInput& model,
                   std::vector<double>& lu,
                   std::vector<double>& rhs_work,
                   SolveResult& result) {
  const std::uint32_t n = model.node_count;
  const int p = static_cast<int>(model.half_width);
  const std::uint32_t stride = model.coefficient_stride;

  double scale = 0.0;
  double min_diagonal_row_ratio = 1.0;
  lu.resize(static_cast<std::size_t>(n) * stride);
  for (std::uint32_t i = 0; i < n; ++i) {
    double row_square = 0.0;
    double diagonal = 0.0;
    const std::size_t row_base = static_cast<std::size_t>(i) * stride;
    for (std::uint32_t k = 0; k < stride; ++k) {
      const double value = model.coefficients[row_base + k];
      lu[row_base + k] = value;
      const double abs_value = std::abs(value);
      if (abs_value > scale) scale = abs_value;
      row_square += value * value;
      if (static_cast<int>(k) == p) diagonal = value;
    }
    const double row_norm = std::sqrt(row_square);
    const double ratio =
        row_norm > 0.0 ? std::abs(diagonal) / row_norm : 0.0;
    min_diagonal_row_ratio = std::min(min_diagonal_row_ratio, ratio);
  }
  if (scale == 0.0 || !std::isfinite(scale)) return false;

  rhs_work = model.rhs;

  double min_pivot_scale_ratio = 1.0;
  for (int i = 0; i < static_cast<int>(n); ++i) {
    const std::size_t pivot_index =
        static_cast<std::size_t>(i) * stride + static_cast<std::size_t>(p);
    const double pivot = lu[pivot_index];
    if (!std::isfinite(pivot)) return false;
    const double pivot_ratio = std::abs(pivot) / scale;
    min_pivot_scale_ratio = std::min(min_pivot_scale_ratio, pivot_ratio);
    if (std::abs(pivot) <= scale * 1.0e-14) return false;

    const std::size_t pivot_base = static_cast<std::size_t>(i) * stride;
    const int q_end = std::min<int>(static_cast<int>(n) - 1, i + p);
    const int j_end = std::min<int>(static_cast<int>(n) - 1, i + p);
    for (int q = i + 1; q <= q_end; ++q) {
      const std::size_t row_q = static_cast<std::size_t>(q) * stride;
      const int lower_slot = i - q + p;
      const std::size_t factor_index =
          row_q + static_cast<std::size_t>(lower_slot);
      const double multiplier = lu[factor_index] / pivot;
      lu[factor_index] = multiplier;
      rhs_work[q] = std::fma(-multiplier, rhs_work[i], rhs_work[q]);

      for (int j = i + 1; j <= j_end; ++j) {
        const int pivot_slot = j - i + p;
        const int target_slot = j - q + p;
        const double pivot_entry =
            lu[pivot_base + static_cast<std::size_t>(pivot_slot)];
        double& target_entry =
            lu[row_q + static_cast<std::size_t>(target_slot)];
        target_entry = std::fma(-multiplier, pivot_entry, target_entry);
      }
    }
  }

  std::vector<double> x(n);
  for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
    double sum = rhs_work[i];
    const std::size_t row_base = static_cast<std::size_t>(i) * stride;
    const int back_end = std::min<int>(static_cast<int>(n) - 1, i + p);
    for (int j = i + 1; j <= back_end; ++j) {
      const int slot = j - i + p;
      sum = std::fma(-lu[row_base + static_cast<std::size_t>(slot)],
                     x[static_cast<std::size_t>(j)], sum);
    }
    const double diagonal =
        lu[row_base + static_cast<std::size_t>(p)];
    if (diagonal == 0.0 || !std::isfinite(diagonal)) return false;
    x[i] = sum / diagonal;
    if (!std::isfinite(x[i])) return false;
  }

  const ResidualMetrics residual = residualMetricsDouble(model, x);
  if (!std::isfinite(residual.relative) || residual.relative > 1.0e-11) {
    return false;
  }

  result.status = SolveStatus::Solved;
  result.reason = "fast no-pivot banded LU with weighted residual gate";
  result.solution = std::move(x);
  result.relative_residual = residual.relative;
  result.absolute_residual = residual.absolute_weighted;
  result.weighted_denominator = residual.denominator;
  result.matrix_scale = scale;
  result.minimum_diagonal_row_ratio = min_diagonal_row_ratio;
  result.minimum_pivot_scale_ratio = min_pivot_scale_ratio;
  result.refinement_iterations = 0;
  return true;
}

}  // namespace

const char* statusName(SolveStatus status) {
  switch (status) {
    case SolveStatus::Solved: return "SOLVED";
    case SolveStatus::UnstablePivot: return "UNSTABLE_PIVOT";
    case SolveStatus::Singular: return "SINGULAR";
    case SolveStatus::UnstableResidual: return "UNSTABLE_RESIDUAL";
    case SolveStatus::InvalidModel: return "INVALID_MODEL";
  }
  return "UNKNOWN";
}

bool isSolvable(SolveStatus status) { return status == SolveStatus::Solved; }

double computeRelativeResidual(const ModelInput& model,
                              const std::vector<double>& x,
                              double* absolute_weighted,
                              double* denominator_out) {
  ResidualMetrics metrics = residualMetricsDouble(model, x);
  if (absolute_weighted != nullptr) *absolute_weighted = metrics.absolute_weighted;
  if (denominator_out != nullptr) *denominator_out = metrics.denominator;
  return metrics.relative;
}

double weightedResidualNorm(const ModelInput& model,
                           const std::vector<double>& x,
                           double* denominator,
                           double* unweighted_residual) {
  return computeRelativeResidual(model, x, unweighted_residual, denominator);
}

SolveResult BandEngine::solve(const ModelInput& model) {
  SolveResult invalid;
  invalid.status = SolveStatus::InvalidModel;
  if (model.node_count == 0 || model.half_width < 2 || model.half_width > 7) {
    invalid.reason = "node count or half-width outside supported batch contract";
    return invalid;
  }
  const std::uint32_t expected_stride = 2u * model.half_width + 1u;
  if (model.coefficient_stride != expected_stride ||
      model.coefficients.size() !=
          static_cast<std::size_t>(model.node_count) * expected_stride ||
      model.rhs.size() != model.node_count ||
      model.node_ids.size() != model.node_count ||
      (model.weight_kind == 1 && model.weights.size() != model.node_count) ||
      !finiteVector(model.coefficients) || !finiteVector(model.rhs) ||
      (model.weight_kind == 1 && !finiteVector(model.weights))) {
    invalid.reason = "model arrays are inconsistent with its band header";
    return invalid;
  }

  SolveResult fast_result;
  if (fastBandSolve(model, fast_lu_, fast_rhs_, fast_result)) {
    return fast_result;
  }
  return solveWithGepp(model);
}

SolveResult BandEngine::solveWithGepp(const ModelInput& model) {
  SolveResult result;
  result.status = SolveStatus::InvalidModel;

  if (model.node_count == 0 || model.half_width < 2 || model.half_width > 7) {
    result.reason = "node count or half-width outside supported batch contract";
    return result;
  }
  const std::uint32_t expected_stride = 2u * model.half_width + 1u;
  if (model.coefficient_stride != expected_stride ||
      model.coefficients.size() !=
          static_cast<std::size_t>(model.node_count) * expected_stride ||
      model.rhs.size() != model.node_count ||
      model.node_ids.size() != model.node_count ||
      (model.weight_kind == 1 && model.weights.size() != model.node_count) ||
      !finiteVector(model.coefficients) || !finiteVector(model.rhs) ||
      (model.weight_kind == 1 && !finiteVector(model.weights))) {
    result.reason = "model arrays are inconsistent with its band header";
    return result;
  }

  FactorMetrics metrics;
  std::string reason;
  std::vector<double> x;
  if (!factorAndSolve(model, model.rhs, x, work_, row_start_, rhs_work_,
                      metrics, reason)) {
    return buildFailure(model, metrics,
                       metrics.exact_singular ? SolveStatus::Singular
                                              : SolveStatus::UnstablePivot,
                       reason);
  }

  result.matrix_scale = metrics.scale;
  result.minimum_diagonal_row_ratio = metrics.minimum_diagonal_row_ratio;
  result.minimum_pivot_scale_ratio = metrics.minimum_pivot_scale_ratio;
  result.solution = std::move(x);

  ResidualMetrics residual = residualMetricsDouble(model, result.solution);
  result.relative_residual = residual.relative;
  result.absolute_residual = residual.absolute_weighted;
  result.weighted_denominator = residual.denominator;

  std::vector<double> residual_vector;
  std::vector<double> correction;
  for (int iteration = 0; iteration < kMaxRefinement; ++iteration) {
    if (result.relative_residual <= kRefinementTarget) break;

    residualVectorExtended(model, result.solution, residual_vector);

    FactorMetrics correction_metrics;
    std::string correction_reason;
    correction.clear();
    if (!factorAndSolve(model, residual_vector, correction, work_, row_start_,
                        rhs_work_, correction_metrics, correction_reason)) {
      result.status = correction_metrics.exact_singular
                          ? SolveStatus::Singular
                          : SolveStatus::UnstablePivot;
      result.reason = "refinement factorization failed: " + correction_reason;
      result.solution.clear();
      return result;
    }

    for (std::uint32_t i = 0; i < model.node_count; ++i) {
      result.solution[i] += correction[i];
    }
    ++result.refinement_iterations;

    residual = residualMetricsDouble(model, result.solution);
    result.relative_residual = residual.relative;
    result.absolute_residual = residual.absolute_weighted;
    result.weighted_denominator = residual.denominator;
  }

  const bool numerically_acceptable =
      std::isfinite(result.relative_residual) &&
      result.relative_residual <= kResidualLimit;
  const bool extreme_pivot_pathology =
      metrics.minimum_diagonal_row_ratio < 1.0e-12 ||
      metrics.minimum_pivot_scale_ratio < 1.0e-14;
  const bool refinement_not_tight =
      result.refinement_iterations > 0 &&
      result.relative_residual > kRefinementTarget;

  if (!numerically_acceptable ||
      (extreme_pivot_pathology && refinement_not_tight)) {
    result.status = SolveStatus::UnstableResidual;
    result.reason = "weighted residual cannot be brought to the stable 1e-10 contract";
    result.solution.clear();
    return result;
  }

  result.status = SolveStatus::Solved;
  result.reason = "banded partial-pivot solve and weighted residual check passed";
  return result;
}

SolveResult solveModel(const ModelInput& model) {
  BandEngine engine;
  return engine.solve(model);
}

}  // namespace blade
