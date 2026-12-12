#include "gsb/kernel.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <stdexcept>

#include <omp.h>

#include "gsb/kernel_inner.hpp"
#include "gsb/partition.hpp"

namespace gsb {

int default_tile_width() { return inner::kTileWidth; }

std::vector<VectorInfo> analyze_batch(const DenseBatch& b) {
    std::vector<VectorInfo> info(b.K);
    for (uint32_t k = 0; k < b.K; ++k) {
        uint32_t nz = 0;
        uint32_t bone = 0;
        for (uint32_t j = 0; j < b.rows; ++j) {
            if (b.at(j, k) != 0.0) {
                ++nz;
                bone = j;
                if (nz > 1) break;
            }
        }
        if (nz == 0) {
            info[k] = {VectorKind::kAllZero, 0};
        } else if (nz == 1) {
            info[k] = {VectorKind::kSingleNonZero, bone};
        } else {
            info[k] = {VectorKind::kNormal, 0};
        }
    }
    return info;
}

WeightClass classify_row(const CsrMatrix& m, uint64_t row) {
    const uint64_t p0 = m.row_ptr[row];
    const uint64_t p1 = m.row_ptr[row + 1];
    double sum_abs = 0.0;
    double max_abs = 0.0;
    for (uint64_t p = p0; p < p1; ++p) {
        const double a = std::fabs(m.value(p));
        sum_abs += a;
        max_abs = std::max(max_abs, a);
    }
    if (sum_abs == 0.0 || p1 - p0 <= 1) {
        return WeightClass::kSingleDominant;
    }
    return (max_abs / sum_abs >= kDominantRatio)
               ? WeightClass::kSingleDominant
               : WeightClass::kMultiMixed;
}

namespace {

// Per-vector degeneracy relevant to one row.
// `single_mask` has bit k set when sub-batch vector k is a single-nonzero
// vector whose bone appears in this row; zero-vector bits are ORed in by the
// caller. Membership is tested via a per-call bone bitmap, so the row's
// non-zeros are scanned once instead of once per special vector.
inline uint8_t row_degen_mask(const uint8_t* zero_mask,
                              const uint8_t* single_bone_present,
                              uint32_t kcnt) {
    uint8_t mask = 0;
    for (uint32_t k = 0; k < kcnt; ++k) {
        if (zero_mask[k] ||
            (single_bone_present != nullptr && single_bone_present[k])) {
            mask |= static_cast<uint8_t>(1u << k);
        }
    }
    return mask;
}

template <typename Vals>
void run_rows(const CsrMatrix& m, const Vals& vals, const double* xptr,
              const DenseBatch& b, const VectorInfo* info, uint32_t klo,
              uint32_t kcnt, const RowPartition& part,
              double* y, uint8_t* degen, WeightClass* wclass,
              int num_threads) {
    const uint32_t K = b.K;
    const uint32_t* cols = m.col_idx.data();
    // Sub-batch-local flags and single-nonzero bone ids.
    std::vector<uint8_t> zero_mask(kcnt, 0);
    std::vector<uint32_t> single_bone(kcnt, UINT32_MAX);
    uint32_t single_count = 0;
    for (uint32_t k = 0; k < kcnt; ++k) {
        const VectorInfo& vi = info[klo + k];
        if (vi.kind == VectorKind::kAllZero) zero_mask[k] = 1;
        if (vi.kind == VectorKind::kSingleNonZero) {
            single_bone[k] = vi.bone;
            ++single_count;
        }
    }

#pragma omp parallel num_threads(num_threads)
    {
        double acc[inner::kTileWidth];
        std::vector<uint8_t> present(
            single_count > 0 ? m.cols : 0, 0);
        std::vector<uint8_t> single_present(single_count > 0 ? kcnt : 0, 0);
        const int tid = omp_get_thread_num();
        const uint32_t sb = part.span_begin[tid];
        const uint32_t se = part.span_begin[tid + 1];
        for (uint32_t s = sb; s < se; ++s) {
            const uint64_t r0 = part.span_lo[s];
            const uint64_t r1 = part.span_hi[s];
            for (uint64_t r = r0; r < r1; ++r) {
                const uint64_t p0 = m.row_ptr[r];
                const uint64_t p1 = m.row_ptr[r + 1];
                double* yout = y + static_cast<std::size_t>(r) * kcnt;
                uint32_t k = 0;
                for (; k + inner::kTileWidth <= kcnt;
                     k += inner::kTileWidth) {
                    inner::row_tile<inner::kTileWidth>(
                        vals, cols, p0, p1, xptr, K, klo + k, acc);
                    for (int t = 0; t < inner::kTileWidth; ++t) {
                        yout[k + t] = acc[t];
                    }
                }
                if (k < kcnt) {
                    inner::row_tail(vals, cols, p0, p1, xptr, K, klo + k,
                                    static_cast<int>(kcnt - k), yout + k);
                }
                if (degen || wclass) {
                    // Single auxiliary sweep over this row: build the bone
                    // membership bitmap and the weight-concentration stats
                    // at the same time, so each non-zero is touched once for
                    // both degeneracy and classification.
                    double sum_abs = 0.0;
                    double max_abs = 0.0;
                    if (single_count > 0) {
                        for (uint64_t p = p0; p < p1; ++p) {
                            const double wa =
                                std::fabs(static_cast<double>(vals[p]));
                            sum_abs += wa;
                            max_abs = std::max(max_abs, wa);
                            if (degen) present[cols[p]] = 1;
                        }
                        if (degen) {
                            for (uint32_t k = 0; k < kcnt; ++k) {
                                if (single_bone[k] != UINT32_MAX &&
                                    present[single_bone[k]]) {
                                    single_present[k] = 1;
                                }
                            }
                            degen[r] = row_degen_mask(zero_mask.data(),
                                                      single_present.data(),
                                                      kcnt);
                            for (uint64_t p = p0; p < p1; ++p) {
                                present[cols[p]] = 0;
                            }
                        }
                        // Classification stats (sum/max) were computed above
                        // regardless of whether degeneracy was requested.
                    } else {
                        if (degen) {
                            degen[r] = row_degen_mask(zero_mask.data(),
                                                      nullptr, kcnt);
                        }
                        for (uint64_t p = p0; p < p1; ++p) {
                            const double wa =
                                std::fabs(static_cast<double>(vals[p]));
                            sum_abs += wa;
                            max_abs = std::max(max_abs, wa);
                        }
                    }
                    if (wclass) {
                        wclass[r] =
                            (sum_abs == 0.0 || (p1 - p0) <= 1 ||
                             max_abs / sum_abs >= kDominantRatio)
                                ? WeightClass::kSingleDominant
                                : WeightClass::kMultiMixed;
                    }
                }
            }
        }
    }
}

RunStats execute(const CsrMatrix& m, const DenseBatch& b, uint32_t klo,
                 uint32_t kcnt, const KernelConfig& cfg, double* y,
                 uint8_t* degen, WeightClass* wclass,
                 const std::vector<VectorInfo>& info_full) {
    const int num_threads =
        cfg.num_threads > 0 ? cfg.num_threads : omp_get_max_threads();

    inner::XView xv;
    if (b.value_type == DType::kF64) {
        xv.from_f64(b.x_f64);
    } else {
        xv.from(b.x_f32);
    }

    const RowPartition part = build_partition(m, num_threads);
    const auto t0 = std::chrono::steady_clock::now();
    if (m.value_type == DType::kF64) {
        run_rows(m, m.val_f64, xv.ptr, b, info_full.data(), klo, kcnt, part,
                 y, degen, wclass, num_threads);
    } else {
        run_rows(m, m.val_f32, xv.ptr, b, info_full.data(), klo, kcnt, part,
                 y, degen, wclass, num_threads);
    }
    const auto t1 = std::chrono::steady_clock::now();

    RunStats st;
    st.elapsed_seconds =
        std::chrono::duration<double>(t1 - t0).count();
    st.nnz = m.nnz();
    st.K = kcnt;
    return st;
}

// Reusable state for multi-tile (streaming) runs: the partition and the
// double-precision X view are built once and shared by every vector tile.
struct ExecContext {
    int num_threads;
    inner::XView xv;
    RowPartition part;
};

static ExecContext make_context(const CsrMatrix& m, const DenseBatch& b,
                                const KernelConfig& cfg) {
    ExecContext ctx;
    ctx.num_threads =
        cfg.num_threads > 0 ? cfg.num_threads : omp_get_max_threads();
    if (b.value_type == DType::kF64) {
        ctx.xv.from_f64(b.x_f64);
    } else {
        ctx.xv.from(b.x_f32);
    }
    ctx.part = build_partition(m, ctx.num_threads);
    return ctx;
}

static RunStats run_with_context(const CsrMatrix& m, const DenseBatch& b,
                                 const ExecContext& ctx, uint32_t klo,
                                 uint32_t kcnt, double* y, uint8_t* degen,
                                 WeightClass* wclass,
                                 const std::vector<VectorInfo>& info_full) {
    const auto t0 = std::chrono::steady_clock::now();
    if (m.value_type == DType::kF64) {
        run_rows(m, m.val_f64, ctx.xv.ptr, b, info_full.data(), klo, kcnt,
                 ctx.part, y, degen, wclass, ctx.num_threads);
    } else {
        run_rows(m, m.val_f32, ctx.xv.ptr, b, info_full.data(), klo, kcnt,
                 ctx.part, y, degen, wclass, ctx.num_threads);
    }
    const auto t1 = std::chrono::steady_clock::now();
    RunStats st;
    st.elapsed_seconds =
        std::chrono::duration<double>(t1 - t0).count();
    st.nnz = m.nnz();
    st.K = kcnt;
    return st;
}

}  // namespace

RunStats spmm_batch(const CsrMatrix& m, const DenseBatch& b,
                    const KernelConfig& cfg, BatchResult& out) {
    const auto info = analyze_batch(b);
    out.y.assign(static_cast<std::size_t>(m.rows) * b.K, 0.0);
    out.weight_class.resize(m.rows);
    std::vector<uint8_t> degen(m.rows, 0);
    RunStats st = execute(m, b, 0, b.K, cfg, out.y.data(), degen.data(),
                          out.weight_class.data(), info);
    out.degenerate.clear();
    for (uint64_t r = 0; r < m.rows; ++r) {
        if (degen[r]) out.degenerate.push_back({r, out.weight_class[r]});
    }
    return st;
}

RunStats spmm_batch_range(const CsrMatrix& m, const DenseBatch& b,
                          uint32_t k_lo, uint32_t k_hi,
                          const KernelConfig& cfg, BatchResult& out) {
    if (k_hi <= k_lo || k_hi > b.K) {
        throw std::invalid_argument("invalid sub-batch range");
    }
    const uint32_t kcnt = k_hi - k_lo;
    const auto info = analyze_batch(b);
    out.y.assign(static_cast<std::size_t>(m.rows) * kcnt, 0.0);
    out.weight_class.resize(m.rows);
    std::vector<uint8_t> degen(m.rows, 0);
    RunStats st = execute(m, b, k_lo, kcnt, cfg, out.y.data(), degen.data(),
                          out.weight_class.data(), info);
    out.degenerate.clear();
    for (uint64_t r = 0; r < m.rows; ++r) {
        if (degen[r]) out.degenerate.push_back({r, out.weight_class[r]});
    }
    return st;
}

StreamResult spmm_stream(
    const CsrMatrix& m, const DenseBatch& b, const KernelConfig& cfg,
    uint32_t tile_K,
    const std::function<void(uint32_t, uint32_t, const double*)>& sink) {
    if (tile_K == 0) tile_K = 8;
    const auto info = analyze_batch(b);
    StreamResult sr;
    sr.weight_class.resize(m.rows);
    std::vector<double> tile_y(
        static_cast<std::size_t>(m.rows) * tile_K);
    const ExecContext ctx = make_context(m, b, cfg);

    // One-time, batch-wide preprocessing (independent of K and of the tile
    // boundaries): weight concentration classes and the de-duplicated
    // degenerate-vertex set. Doing this once keeps every subsequent tile on
    // the pure SpMM fast path.
    {
        std::vector<uint8_t> zero_mask(b.K, 0);
        std::vector<uint32_t> single_bone(b.K, UINT32_MAX);
        uint32_t single_count = 0;
        for (uint32_t k = 0; k < b.K; ++k) {
            if (info[k].kind == VectorKind::kAllZero) zero_mask[k] = 1;
            if (info[k].kind == VectorKind::kSingleNonZero) {
                single_bone[k] = info[k].bone;
                ++single_count;
            }
        }
        std::vector<uint8_t> degen_flag(m.rows, 0);
#pragma omp parallel num_threads(ctx.num_threads)
        {
            std::vector<uint8_t> local_present(single_count ? m.cols : 0);
#pragma omp for schedule(static)
            for (int64_t ri = 0; ri < static_cast<int64_t>(m.rows); ++ri) {
                const uint64_t r = static_cast<uint64_t>(ri);
                const uint64_t p0 = m.row_ptr[r];
                const uint64_t p1 = m.row_ptr[r + 1];
                double sum_abs = 0.0;
                double max_abs = 0.0;
                uint8_t dmask = 0;
                for (uint32_t k = 0; k < b.K; ++k) {
                    if (zero_mask[k]) dmask |= static_cast<uint8_t>(1u << k);
                }
                for (uint64_t p = p0; p < p1; ++p) {
                    const double wa = std::fabs(m.value(p));
                    sum_abs += wa;
                    max_abs = std::max(max_abs, wa);
                    if (single_count) local_present[m.col_idx[p]] = 1;
                }
                if (single_count) {
                    for (uint32_t k = 0; k < b.K; ++k) {
                        if (single_bone[k] != UINT32_MAX &&
                            local_present[single_bone[k]]) {
                            dmask |= static_cast<uint8_t>(1u << k);
                        }
                    }
                    for (uint64_t p = p0; p < p1; ++p) {
                        local_present[m.col_idx[p]] = 0;
                    }
                }
                degen_flag[r] = dmask;
                sr.weight_class[r] =
                    (sum_abs == 0.0 || (p1 - p0) <= 1 ||
                     max_abs / sum_abs >= kDominantRatio)
                        ? WeightClass::kSingleDominant
                        : WeightClass::kMultiMixed;
            }
        }
        for (uint64_t r = 0; r < m.rows; ++r) {
            if (degen_flag[r]) {
                sr.degenerate.push_back({r, sr.weight_class[r]});
            }
        }
    }

    double compute_seconds = 0.0;
    for (uint32_t lo = 0; lo < b.K;) {
        const uint32_t hi = std::min(b.K, lo + tile_K);
        const uint32_t kcnt = hi - lo;
        if (kcnt == tile_K) {
            const RunStats st = run_with_context(
                m, b, ctx, lo, kcnt, tile_y.data(), nullptr, nullptr, info);
            compute_seconds += st.elapsed_seconds;
            sink(lo, hi, tile_y.data());
        } else {
            std::vector<double> tail(
                static_cast<std::size_t>(m.rows) * kcnt);
            const RunStats st = run_with_context(
                m, b, ctx, lo, kcnt, tail.data(), nullptr, nullptr, info);
            compute_seconds += st.elapsed_seconds;
            sink(lo, hi, tail.data());
        }
        lo = hi;
    }
    sr.stats.elapsed_seconds = compute_seconds;
    sr.stats.nnz = m.nnz();
    sr.stats.K = b.K;
    return sr;
}

}  // namespace gsb
