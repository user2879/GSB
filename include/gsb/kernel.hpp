#pragma once
#include <cstdint>
#include <functional>
#include <vector>

#include "gsb/types.hpp"

namespace gsb {

enum class VectorKind : uint8_t {
    kNormal = 0,
    kAllZero = 1,
    kSingleNonZero = 2,
};

struct VectorInfo {
    VectorKind kind = VectorKind::kNormal;
    // Valid when kind == kSingleNonZero: the unique bone carrying a value.
    uint32_t bone = 0;
};

// Classify every vector of a batch (zero, single-nonzero, normal).
std::vector<VectorInfo> analyze_batch(const DenseBatch& b);

// Weight concentration class of one CSR row, derived only from the row's
// weights (see kDominantRatio). Independent of vectors and batch splitting.
WeightClass classify_row(const CsrMatrix& m, uint64_t row);

struct KernelConfig {
    int num_threads = 1;
};

struct RunStats {
    double elapsed_seconds = 0.0;
    uint64_t nnz = 0;
    uint32_t K = 0;
    double nnz_per_second() const {
        return elapsed_seconds > 0.0 ? nnz / elapsed_seconds : 0.0;
    }
    // MAC operations (one multiply-add per nonzero per batch vector).
    double mac_per_second() const { return nnz_per_second() * K; }
};

// Full batch: Y = A * X for all K vectors, plus classification and the
// de-duplicated degenerate-vertex list. Deterministic for a given input,
// independent of num_threads.
RunStats spmm_batch(const CsrMatrix& m, const DenseBatch& b,
                    const KernelConfig& cfg, BatchResult& out);

// Contiguous sub-batch: vectors [k_lo, k_hi) of the same batch.
// BatchResult::y is stored with local width (k_hi - k_lo), row-major.
// Classification is identical to the full-batch run; degenerate vertices
// are those affected by vectors inside this sub-batch.
RunStats spmm_batch_range(const CsrMatrix& m, const DenseBatch& b,
                          uint32_t k_lo, uint32_t k_hi,
                          const KernelConfig& cfg, BatchResult& out);

// Streaming, memory-bounded execution. The K batch vectors are processed in
// contiguous tiles of at most tile_K vectors; the callback is invoked once
// per tile with that tile's row-major output. Classification and the
// degenerate set are derived only from the first tile (they are batch-split
// independent) and handed back once. Peak working memory is O(matrix +
// rows*tile_K), i.e. independent of K.
struct StreamResult {
    std::vector<WeightClass> weight_class;
    std::vector<DegenerateVertex> degenerate;
    RunStats stats;
};

StreamResult spmm_stream(
    const CsrMatrix& m, const DenseBatch& b, const KernelConfig& cfg,
    uint32_t tile_K,
    const std::function<void(uint32_t k_lo, uint32_t k_hi,
                             const double* tile_y)>& sink);

int default_tile_width();

}  // namespace gsb
