#pragma once

#include "seedlab/types.hpp"

#include <map>
#include <string>
#include <vector>

namespace seedlab {

std::vector<BatchResult> analyze(const LoadedData& data,
                                 const KernelOptions& options = {});

// Deterministic canonical ordering used by both CSV and JSON outputs.
std::vector<const BatchResult*> ordered_for_estimates(
    const std::vector<BatchResult>& results);
std::vector<const BatchResult*> ordered_for_ranking(
    const std::vector<BatchResult>& results);

}  // namespace seedlab
