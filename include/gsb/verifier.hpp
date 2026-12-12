#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "gsb/types.hpp"

namespace gsb {

constexpr double kAbsTol = 1e-9;
constexpr double kRelTol = 1e-12;
constexpr double kRelFloor = 1e-8;
constexpr double kRelCeil = 1e8;

struct VerifyReport {
    bool ok = false;
    uint64_t checked = 0;
    uint64_t abs_failures = 0;
    uint64_t rel_failures = 0;
    double max_abs_err = 0.0;
    double max_rel_err = 0.0;
    uint64_t class_mismatches = 0;
    uint64_t degenerate_missing = 0;
    uint64_t degenerate_extra = 0;
    uint64_t degenerate_duplicates = 0;
    std::string first_failure;
};

// Independently recompute expected classes / degenerate set from the inputs
// and compare every output element against the static-export reference.
VerifyReport verify_output(const CsrMatrix& m, const DenseBatch& b,
                           const BatchResult& got,
                           const std::vector<double>& ref,
                           uint32_t k_lo = 0, uint32_t k_hi = 0);

}  // namespace gsb
