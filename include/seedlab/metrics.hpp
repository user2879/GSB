#pragma once

#include "seedlab/types.hpp"

namespace seedlab {

double kendall_tau_b(const std::vector<BatchResult>& results);
EvaluationReport evaluate_against_references(std::vector<BatchResult>& results);

}  // namespace seedlab
