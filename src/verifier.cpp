#include "gsb/verifier.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "gsb/kernel.hpp"

namespace gsb {

namespace {

bool within_tolerance(double refv, double gotv, double& abs_err,
                      double& rel_err, bool& rel_checked) {
    abs_err = std::fabs(gotv - refv);
    rel_checked = std::fabs(refv) >= kRelFloor &&
                  std::fabs(refv) <= kRelCeil;
    rel_err = rel_checked ? abs_err / std::fabs(refv) : 0.0;
    if (abs_err > kAbsTol) return false;
    if (rel_checked && rel_err > kRelTol) return false;
    return true;
}

}  // namespace

VerifyReport verify_output(const CsrMatrix& m, const DenseBatch& b,
                           const BatchResult& got,
                           const std::vector<double>& ref, uint32_t k_lo,
                           uint32_t k_hi) {
    if (k_hi == 0) {
        k_lo = 0;
        k_hi = b.K;
    }
    const uint32_t kcnt = k_hi - k_lo;
    VerifyReport rep;

    const auto vin = analyze_batch(b);

    // ---- element-wise values against the static-export reference ----
    for (uint64_t r = 0; r < m.rows; ++r) {
        for (uint32_t k = 0; k < kcnt; ++k) {
            const double rv =
                ref[static_cast<std::size_t>(r) * b.K + (k_lo + k)];
            const double gv =
                got.y[static_cast<std::size_t>(r) * kcnt + k];
            double abs_err, rel_err;
            bool rel_checked;
            ++rep.checked;
            if (!within_tolerance(rv, gv, abs_err, rel_err, rel_checked)) {
                if (rel_checked && rel_err > kRelTol) {
                    ++rep.rel_failures;
                } else {
                    ++rep.abs_failures;
                }
                if (rep.first_failure.empty()) {
                    rep.first_failure =
                        "value mismatch row=" + std::to_string(r) +
                        " k=" + std::to_string(k_lo + k) +
                        " ref=" + std::to_string(rv) +
                        " got=" + std::to_string(gv);
                }
            }
            rep.max_abs_err = std::max(rep.max_abs_err, abs_err);
            if (rel_checked) {
                rep.max_rel_err = std::max(rep.max_rel_err, rel_err);
            }
        }
    }

    // ---- weight concentration classes (matrix-only, independent of split) ----
    for (uint64_t r = 0; r < m.rows; ++r) {
        const WeightClass expect = classify_row(m, r);
        if (got.weight_class[r] != expect) {
            ++rep.class_mismatches;
            if (rep.first_failure.empty()) {
                rep.first_failure =
                    "class mismatch row=" + std::to_string(r);
            }
        }
    }

    // ---- expected degenerate vertices for this (sub-)batch ----
    std::vector<uint8_t> expect_flag(m.rows, 0);
    for (uint32_t k = k_lo; k < k_hi; ++k) {
        const VectorInfo& vi = vin[k];
        if (vi.kind == VectorKind::kAllZero) {
            std::fill(expect_flag.begin(), expect_flag.end(), 1);
        } else if (vi.kind == VectorKind::kSingleNonZero) {
            for (uint64_t r = 0; r < m.rows; ++r) {
                const uint64_t p0 = m.row_ptr[r];
                const uint64_t p1 = m.row_ptr[r + 1];
                for (uint64_t p = p0; p < p1; ++p) {
                    if (m.col_idx[p] == vi.bone) {
                        expect_flag[r] = 1;
                        break;
                    }
                }
            }
        }
    }

    std::unordered_set<uint64_t> seen;
    uint64_t prev = UINT64_MAX;
    for (const auto& d : got.degenerate) {
        if (seen.count(d.vertex_id)) {
            ++rep.degenerate_duplicates;
        }
        seen.insert(d.vertex_id);
        if (prev != UINT64_MAX && d.vertex_id <= prev) {
            ++rep.degenerate_duplicates;  // order violation treated as dup
        }
        prev = d.vertex_id;
        if (d.vertex_id >= m.rows || !expect_flag[d.vertex_id]) {
            ++rep.degenerate_extra;
            if (rep.first_failure.empty()) {
                rep.first_failure =
                    "unexpected degenerate vertex=" +
                    std::to_string(d.vertex_id);
            }
        }
        if (d.vertex_id < m.rows &&
            d.weight_class != got.weight_class[d.vertex_id]) {
            ++rep.class_mismatches;
        }
    }
    for (uint64_t r = 0; r < m.rows; ++r) {
        if (expect_flag[r] && !seen.count(r)) {
            ++rep.degenerate_missing;
            if (rep.first_failure.empty()) {
                rep.first_failure =
                    "missing degenerate vertex=" + std::to_string(r);
            }
        }
    }

    rep.ok = rep.abs_failures == 0 && rep.rel_failures == 0 &&
             rep.class_mismatches == 0 && rep.degenerate_missing == 0 &&
             rep.degenerate_extra == 0 &&
             rep.degenerate_duplicates == 0;
    return rep;
}

}  // namespace gsb
