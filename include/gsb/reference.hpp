#pragma once

#include <cstdint>
#include <vector>

#include "gsb/types.hpp"

namespace gsb {

// Serial, deterministic reference: double precision, CSR non-zeros swept in
// column order, batch vectors accumulated inside each non-zero step. This is
// the exact operation sequence used by the parallel kernel, so its output is
// what a correct static export must match bit-for-bit.
std::vector<double> reference_spmm(const CsrMatrix& m, const DenseBatch& b);

}  // namespace gsb
