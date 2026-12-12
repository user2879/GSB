#include <cassert>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>

#include "gsb/generator.hpp"
#include "gsb/kernel.hpp"
#include "gsb/reference.hpp"
#include "gsb/verifier.hpp"

using namespace gsb;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::cerr << "CHECK failed: " #cond " at " << __FILE__     \
                      << ":" << __LINE__ << "\n";                      \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

void test_value_accuracy_and_classes(bool f32, bool skewed) {
    GenConfig g;
    g.rows = 20'000;
    g.cols = 192;
    g.K = 32;
    g.skewed = skewed;
    g.f32_values = f32;
    g.seed = f32 ? 7 : 11;
    Corpus c = generate_corpus(g);
    const auto ref = reference_spmm(c.matrix, c.batch);

    for (int threads : {1, 2, 4, 8}) {
        KernelConfig cfg;
        cfg.num_threads = threads;
        BatchResult out;
        spmm_batch(c.matrix, c.batch, cfg, out);
        const VerifyReport rep =
            verify_output(c.matrix, c.batch, out, ref);
        CHECK(rep.ok);
        CHECK(rep.max_abs_err <= kAbsTol);
        if (rep.checked > 0 && rep.max_rel_err > 0) {
            CHECK(rep.max_rel_err <= kRelTol);
        }
    }
}

void test_subbatch_determinism() {
    GenConfig g;
    g.rows = 10'000;
    g.K = 64;
    g.seed = 23;
    Corpus c = generate_corpus(g);
    KernelConfig cfg;
    cfg.num_threads = 4;
    BatchResult full;
    spmm_batch(c.matrix, c.batch, cfg, full);

    const uint32_t cuts[] = {0, 1, 3, 8, 17, 33, 48, 64};
    for (std::size_t i = 1; i < sizeof(cuts) / sizeof(cuts[0]); ++i) {
        const uint32_t lo = cuts[i - 1];
        const uint32_t hi = cuts[i];
        BatchResult part;
        spmm_batch_range(c.matrix, c.batch, lo, hi, cfg, part);
        for (uint64_t r = 0; r < c.matrix.rows; ++r) {
            for (uint32_t k = lo; k < hi; ++k) {
                CHECK(part.y[r * (hi - lo) + (k - lo)] ==
                      full.y[r * c.batch.K + k]);
            }
            CHECK(part.weight_class[r] == full.weight_class[r]);
        }
    }
}

void test_degenerate_semantics() {
    // Hand-built 4-bone batch: k0 all zero, k1 single nonzero at bone 2,
    // k2 normal.
    CsrMatrix m;
    m.rows = 3;
    m.cols = 4;
    m.value_type = DType::kF64;
    m.row_ptr = {0, 2, 5, 9};
    m.col_idx = {0, 2, 1, 2, 3, 0, 1, 2, 3};
    m.val_f64 = {0.9, 0.1,
                 0.45, 0.3, 0.25,
                 0.25, 0.25, 0.25, 0.25};

    DenseBatch b;
    b.rows = 4;
    b.K = 3;
    b.value_type = DType::kF64;
    b.x_f64.assign(4 * 3, 0.0);
    // k0: zero. k1: only bone 2 set. k2: every bone set.
    b.x_f64[2 * 3 + 1] = 5.0;
    for (uint32_t j = 0; j < 4; ++j) b.x_f64[j * 3 + 2] = 1.0 + j;

    KernelConfig cfg;
    cfg.num_threads = 2;
    BatchResult out;
    spmm_batch(m, b, cfg, out);

    // k0 is zero -> every vertex degenerate; no vertex may repeat.
    CHECK(out.degenerate.size() == m.rows);
    for (std::size_t i = 0; i < out.degenerate.size(); ++i) {
        CHECK(out.degenerate[i].vertex_id == i);
    }
    // Even with a zero vector the class is still derived from weights.
    CHECK(out.weight_class[0] == WeightClass::kSingleDominant);  // 0.9/1.0
    CHECK(out.weight_class[1] == WeightClass::kMultiMixed);
    CHECK(out.weight_class[2] == WeightClass::kMultiMixed);

    // Drop the zero vector: only rows referencing bone 2 are degenerate.
    BatchResult sub;
    spmm_batch_range(m, b, 1, 3, cfg, sub);
    // k1 (bone 2): rows 0 and 1 reference bone 2; row 2 also references 2.
    CHECK(sub.degenerate.size() == 3);
    CHECK(sub.y.size() == m.rows * 2);

    // k2 only: no degenerate vertices.
    BatchResult normal;
    spmm_batch_range(m, b, 2, 3, cfg, normal);
    CHECK(normal.degenerate.empty());
}

void test_long_rows_complete() {
    GenConfig g;
    g.rows = 5'000;
    g.K = 16;
    g.skewed = true;
    g.skew_fraction = 0.5;
    Corpus c = generate_corpus(g);
    // Every row must keep its declared length.
    for (uint64_t r = 0; r < c.matrix.rows; ++r) {
        CHECK(c.matrix.row_ptr[r + 1] - c.matrix.row_ptr[r] >=
              static_cast<uint64_t>(g.min_nnz));
    }
    const auto ref = reference_spmm(c.matrix, c.batch);
    KernelConfig cfg;
    cfg.num_threads = 8;
    BatchResult out;
    spmm_batch(c.matrix, c.batch, cfg, out);
    const VerifyReport rep = verify_output(c.matrix, c.batch, out, ref);
    CHECK(rep.ok);
}

void test_classification_with_special_vectors() {
    // Single-nonzero vector present; classification must remain correct even
    // though the degenerate bitmap path is exercised.
    GenConfig g;
    g.rows = 8'000;
    g.K = 12;
    g.zero_vectors = 1;
    g.single_vectors = 2;
    g.seed = 99;
    Corpus c = generate_corpus(g);
    const auto ref = reference_spmm(c.matrix, c.batch);
    for (int threads : {1, 3, 8}) {
        KernelConfig cfg;
        cfg.num_threads = threads;
        BatchResult out;
        spmm_batch(c.matrix, c.batch, cfg, out);
        const VerifyReport rep =
            verify_output(c.matrix, c.batch, out, ref);
        CHECK(rep.ok);
        // Every vertex touches the all-zero vector -> all degenerate.
        CHECK(out.degenerate.size() == c.matrix.rows);
    }
}

}  // namespace

int main() {
    test_value_accuracy_and_classes(false, false);
    test_value_accuracy_and_classes(true, false);
    test_value_accuracy_and_classes(false, true);
    test_subbatch_determinism();
    test_degenerate_semantics();
    test_long_rows_complete();
    test_classification_with_special_vectors();
    if (g_failures == 0) {
        std::cout << "all tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " test failure(s)\n";
    return 1;
}
