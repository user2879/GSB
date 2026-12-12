#pragma once

#include <cstddef>
#include <cstdint>

#include "gsb/types.hpp"

namespace gsb {

struct MemStats {
    // Bytes streamed from storage for the matrix structure and values.
    std::size_t matrix_bytes = 0;
    // Bytes streamed for the batch vectors.
    std::size_t vector_bytes = 0;
    // Resident (in-memory) footprint of the matrix arrays.
    std::size_t matrix_resident = 0;
    std::size_t batch_resident = 0;

    std::size_t total_read() const {
        return matrix_bytes + vector_bytes;
    }
    // Requirement 6: total matrix+vector read must stay within 1.2x the
    // matrix's own byte size, and must not grow proportionally with K.
    double read_to_matrix_ratio() const {
        return matrix_bytes == 0 ? 0.0
                                 : static_cast<double>(total_read()) /
                                       static_cast<double>(matrix_bytes);
    }
};

MemStats measure_mem(const CsrMatrix& m, const DenseBatch& b,
                     std::size_t matrix_file_bytes,
                     std::size_t batch_file_bytes);

}  // namespace gsb
