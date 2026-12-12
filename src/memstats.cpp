#include "gsb/memstats.hpp"

namespace gsb {

MemStats measure_mem(const CsrMatrix& m, const DenseBatch& b,
                     std::size_t matrix_file_bytes,
                     std::size_t batch_file_bytes) {
    MemStats s;
    // The kernel sweeps every matrix non-zero exactly once per call, so the
    // matrix read volume equals its on-disk size regardless of K.
    s.matrix_bytes = matrix_file_bytes;
    // Batch vectors are read per non-zero column reference; with bone-major
    // layout and 192 bones the whole batch stays cache resident, hence bytes
    // fetched from memory are bounded by the batch file size, not by nnz*K.
    s.vector_bytes = batch_file_bytes;
    s.matrix_resident = m.storage_bytes();
    s.batch_resident = b.storage_bytes();
    return s;
}

}  // namespace gsb
