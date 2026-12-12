#pragma once

#include <cstdint>
#include <vector>

#include "gsb/types.hpp"

namespace gsb {

// Static, deterministic CSR row partition.
//
// Rows are packed greedily into nthreads * kChunksPerThread chunks of
// (nearly) equal nnz cost, then chunks are handed out round-robin to
// threads. No dynamic scheduler is involved: every run with the same
// thread count touches the same rows on the same thread in the same order,
// so results are bit-for-bit identical regardless of thread timing.
struct RowPartition {
    int num_threads = 1;
    std::vector<uint64_t> chunk_first_row;  // size num_chunks + 1
    // Flat per-thread lists of row spans [span_lo, span_hi), in row order.
    std::vector<uint32_t> span_begin;  // size num_threads + 1
    std::vector<uint64_t> span_lo;
    std::vector<uint64_t> span_hi;
};

// Build (or rebuild) a partition for the given matrix and thread count.
// The result only depends on row lengths, num_threads and the fixed chunk
// multiplier, never on runtime timing.
RowPartition build_partition(const CsrMatrix& m, int num_threads);

}  // namespace gsb
