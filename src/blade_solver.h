#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace blade {

enum class SolveStatus : std::uint8_t {
  Solved = 0,
  UnstablePivot = 1,
  Singular = 2,
  UnstableResidual = 3,
  InvalidModel = 4,
};

const char* statusName(SolveStatus status);
bool isSolvable(SolveStatus status);

struct ModelInput {
  std::string model_id;
  std::uint32_t node_count = 0;
  std::uint8_t half_width = 0;
  std::uint8_t weight_kind = 0;  // 0 = unweighted baseline; 1 = n explicit weights
  double weighted_baseline = 0.0;
  std::vector<std::int64_t> node_ids;
  // Row-major centered band storage:
  // a[i * stride + (j - i + half_width)] == A(i, j), for |i-j| <= half_width.
  // stride == 2 * half_width + 1. Slots outside the matrix are zero.
  std::uint32_t coefficient_stride = 0;
  std::vector<double> coefficients;
  std::vector<double> rhs;
  std::vector<double> weights;
};

struct SolveResult {
  SolveStatus status = SolveStatus::InvalidModel;
  std::string reason;
  std::vector<double> solution;
  double relative_residual = 0.0;
  double absolute_residual = 0.0;
  double weighted_denominator = 0.0;
  double matrix_scale = 0.0;
  double minimum_diagonal_row_ratio = 0.0;
  double minimum_pivot_scale_ratio = 1.0;
  int refinement_iterations = 0;
};

// One-shot deterministic entry point. Every call is independent and the same
// model always yields bit-identical results regardless of thread scheduling.
SolveResult solveModel(const ModelInput& model);

// Reusable solver engine. Worker threads keep one thread_local instance so the
// band work buffers are reused across the models they process.
class BandEngine {
 public:
  SolveResult solve(const ModelInput& model);

 private:
  SolveResult solveWithGepp(const ModelInput& model);

  std::vector<double> work_;
  std::vector<int> row_start_;
  std::vector<double> rhs_work_;
  std::vector<double> fast_lu_;
  std::vector<double> fast_rhs_;
};

// Double-precision weighted two-norm relative residual for a candidate x.
// When denominator_out is non-null it receives the model baseline actually
// used (positive weighted_baseline, else weighted RHS norm, else RHS norm).
double computeRelativeResidual(const ModelInput& model,
                               const std::vector<double>& x,
                               double* absolute_weighted = nullptr,
                               double* denominator_out = nullptr);

// Backwards-compatible alias used by early tests/tools.
double weightedResidualNorm(const ModelInput& model,
                            const std::vector<double>& x,
                            double* denominator = nullptr,
                            double* unweighted_residual = nullptr);

}  // namespace blade
