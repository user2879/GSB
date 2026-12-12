#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb {

// Weight concentration class of a skinning row.
// SINGLE_DOMINANT: one bone carries at least kDominantRatio of the row's
// absolute weight (or the row contains a single significant weight).
// MULTI_MIXED:     the row's weight is spread across several bones.
enum class WeightClass : uint8_t {
    kSingleDominant = 0,
    kMultiMixed = 1,
};

constexpr double kDominantRatio = 0.8;

enum class DType : uint32_t {
    kF32 = 0,
    kF64 = 1,
};

std::size_t dtype_size(DType dt);
const char* dtype_name(DType dt);

// CSR sparse matrix. Row pointers are 64-bit so nnz is not limited to 2^31.
// Column indices are 32-bit bone ids; weights are stored in their native
// precision (f32 or f64), the kernels always accumulate in f64.
struct CsrMatrix {
    uint64_t rows = 0;
    uint32_t cols = 0;
    DType value_type = DType::kF64;
    std::vector<uint64_t> row_ptr;  // size rows + 1
    std::vector<uint32_t> col_idx;  // size nnz
    std::vector<float> val_f32;     // used when value_type == kF32
    std::vector<double> val_f64;    // used when value_type == kF64

    uint64_t nnz() const {
        return row_ptr.empty() ? 0 : row_ptr.back();
    }
    std::size_t value_bytes() const {
        return nnz() * dtype_size(value_type);
    }
    std::size_t storage_bytes() const {
        return row_ptr.capacity() * sizeof(uint64_t) +
               col_idx.capacity() * sizeof(uint32_t) +
               val_f32.capacity() * sizeof(float) +
               val_f64.capacity() * sizeof(double);
    }
    double value(uint64_t p) const {
        return value_type == DType::kF32 ? static_cast<double>(val_f32[p])
                                         : val_f64[p];
    }
};

// Dense set of batch vectors.
// Layout is column (bone) major: X[bone * K + k], so every vector of the
// batch reads the same contiguous cache line while sweeping a CSR row.
struct DenseBatch {
    uint32_t rows = 0;  // number of bones / matrix columns
    uint32_t K = 0;     // number of vectors in the batch
    DType value_type = DType::kF64;
    std::vector<float> x_f32;  // size rows * K when f32
    std::vector<double> x_f64; // size rows * K when f64

    std::size_t size() const { return static_cast<std::size_t>(rows) * K; }
    std::size_t storage_bytes() const {
        return x_f32.capacity() * sizeof(float) +
               x_f64.capacity() * sizeof(double);
    }
    double at(uint32_t bone, uint32_t k) const {
        const std::size_t idx = static_cast<std::size_t>(bone) * K + k;
        return value_type == DType::kF32 ? static_cast<double>(x_f32[idx])
                                         : x_f64[idx];
    }
};

struct DegenerateVertex {
    uint64_t vertex_id;
    WeightClass weight_class;

    bool operator==(const DegenerateVertex& o) const {
        return vertex_id == o.vertex_id && weight_class == o.weight_class;
    }
};

struct BatchResult {
    // row-major output, M * K doubles: Y[row * K + k]
    std::vector<double> y;
    // one entry per matrix row
    std::vector<WeightClass> weight_class;
    // degenerate vertices, sorted and de-duplicated by vertex id
    std::vector<DegenerateVertex> degenerate;

    double* row(uint64_t r, uint32_t K) { return y.data() + r * K; }
};

// On-disk binary formats (all little endian).
// Matrix file:
//   magic "GSBMAT1", u32 value_dtype, u64 rows, u32 cols, u64 nnz,
//   u64[rows+1] row_ptr, u32[nnz] col_idx, values[nnz] in value_dtype.
// Batch file:
//   magic "GSBVEC1", u32 value_dtype, u32 rows(bones), u32 K,
//   values[rows*K] in value_dtype, bone-major layout.
// Reference file:
//   magic "GSBREF1", u64 rows, u32 K, f64[rows*K] row-major.
// Result file:
//   magic "GSBOUT1", u64 rows, u32 K, f64[rows*K] row-major,
//   u8[rows] weight class (0 single-dominant, 1 multi-mixed),
//   u64 degenerate_count, then pairs (u64 vertex_id, u8 weight_class).
constexpr char kMatrixMagic[8] = {'G', 'S', 'B', 'M', 'A', 'T', '1', '\0'};
constexpr char kBatchMagic[8] = {'G', 'S', 'B', 'V', 'E', 'C', '1', '\0'};
constexpr char kRefMagic[8] = {'G', 'S', 'B', 'R', 'E', 'F', '1', '\0'};
constexpr char kOutMagic[8] = {'G', 'S', 'B', 'O', 'U', 'T', '1', '\0'};
// Streaming result: header identical to GSBOUT1, followed by tile_count
// blocks of (u32 k_lo, u32 k_hi, f64[rows * (k_hi-k_lo)] row-major), then
// u8[rows] weight class and the degenerate-vertex table. Reading the file
// never requires materializing all K vectors at once.
constexpr char kStreamMagic[8] = {'G', 'S', 'B', 'S', 'T', 'R', '1', '\0'};

}  // namespace gsb
