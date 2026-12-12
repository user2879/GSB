#pragma once

#include <cstdint>
#include <random>
#include <string>

#include "gsb/types.hpp"

namespace gsb {

struct GenConfig {
    uint64_t rows = 1'000'000;
    uint32_t cols = 192;       // bone count
    uint32_t K = 8;
    int min_nnz = 3;
    int max_nnz = 64;
    bool skewed = false;       // long rows (>=48 non-zeros) clustered
    double skew_fraction = 0.1;
    bool f32_values = false;   // store weights/vectors as float
    uint64_t seed = 20261212;
    // Number of forced all-zero and single-nonzero vectors in the batch.
    int zero_vectors = 1;
    int single_vectors = 1;
};

struct Corpus {
    CsrMatrix matrix;
    DenseBatch batch;
};

Corpus generate_corpus(const GenConfig& cfg);

}  // namespace gsb
