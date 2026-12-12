#include "gsb/reference.hpp"

namespace gsb {

std::vector<double> reference_spmm(const CsrMatrix& m, const DenseBatch& b) {
    const uint64_t rows = m.rows;
    const uint32_t K = b.K;
    std::vector<double> y(static_cast<std::size_t>(rows) * K, 0.0);

    for (uint64_t r = 0; r < rows; ++r) {
        const uint64_t p0 = m.row_ptr[r];
        const uint64_t p1 = m.row_ptr[r + 1];
        double* out = y.data() + static_cast<std::size_t>(r) * K;
        for (uint64_t p = p0; p < p1; ++p) {
            const double w = m.value(p);
            const uint32_t bone = m.col_idx[p];
            for (uint32_t k = 0; k < K; ++k) {
                out[k] += w * b.at(bone, k);
            }
        }
    }
    return y;
}

}  // namespace gsb
