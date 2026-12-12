#include <algorithm>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

#include <omp.h>

#include "gsb/generator.hpp"
#include "gsb/io.hpp"
#include "gsb/kernel.hpp"
#include "gsb/memstats.hpp"
#include "gsb/reference.hpp"
#include "gsb/verifier.hpp"
#include "memory.hpp"

using namespace gsb;

namespace {

struct Args {
    std::string cmd;
    std::vector<std::string> pos;
    int threads = omp_get_max_threads();
    int warmups = 2;
    int iters = 5;
    int tile_k = 8;
    uint64_t rows = 1'000'000;
    uint32_t cols = 192;
    uint32_t K = 8;
    int min_nnz = 3;
    int max_nnz = 64;
    bool skewed = false;
    bool f32 = false;
    uint64_t seed = 20261212;
};

uint64_t to_u64(const std::string& s) { return std::stoull(s); }

Args parse_args(int argc, char** argv) {
    Args a;
    if (argc >= 2) a.cmd = argv[1];
    for (int i = 2; i < argc; ++i) {
        const std::string f = argv[i];
        auto next = [&]() {
            if (i + 1 >= argc) {
                throw std::runtime_error("missing value for " + f);
            }
            return std::string(argv[++i]);
        };
        if (f == "--threads") a.threads = std::stoi(next());
        else if (f == "--warmups") a.warmups = std::stoi(next());
        else if (f == "--iters") a.iters = std::stoi(next());
        else if (f == "--tile-k") a.tile_k = std::stoi(next());
        else if (f == "--rows") a.rows = to_u64(next());
        else if (f == "--cols") a.cols = static_cast<uint32_t>(to_u64(next()));
        else if (f == "--K") a.K = static_cast<uint32_t>(to_u64(next()));
        else if (f == "--min-nnz") a.min_nnz = std::stoi(next());
        else if (f == "--max-nnz") a.max_nnz = std::stoi(next());
        else if (f == "--skewed") a.skewed = true;
        else if (f == "--f32") a.f32 = true;
        else if (f == "--seed") a.seed = to_u64(next());
        else if (!f.empty() && f[0] == '-')
            throw std::runtime_error("unknown flag: " + f);
        else a.pos.push_back(f);
    }
    return a;
}

void usage() {
    std::cerr
        << "usage:\n"
        << "  gsb gen   --rows N --cols C --K k [--skewed] [--f32]\n"
        << "            MATRIX.gsbm BATCH.gsbv REF.gsbr\n"
        << "  gsb run   [--threads T] MATRIX.gsbm BATCH.gsbv OUT.gsbo\n"
        << "  gsb verify MATRIX.gsbm BATCH.gsbv REF.gsbr OUT.gsbo\n"
        << "  gsb determinism [--threads T] MATRIX.gsbm BATCH.gsbv\n"
        << "  gsb bench [--threads T] [--warmups W] [--iters I]\n"
        << "            MATRIX.gsbm BATCH.gsbv\n"
        << "  gsb run-stream [--threads T] [--tile-k W]\n"
        << "            MATRIX.gsbm BATCH.gsbv OUT.gsbs\n"
        << "  gsb verify-stream MATRIX.gsbm BATCH.gsbv REF.gsbr OUT.gsbs\n";
}

GenConfig gen_config(const Args& a) {
    GenConfig g;
    g.rows = a.rows;
    g.cols = a.cols;
    g.K = a.K;
    g.min_nnz = a.min_nnz;
    g.max_nnz = a.max_nnz;
    g.skewed = a.skewed;
    g.f32_values = a.f32;
    g.seed = a.seed;
    return g;
}

int cmd_gen(const Args& a) {
    if (a.pos.size() != 3) { usage(); return 2; }
    Corpus c = generate_corpus(gen_config(a));
    write_matrix(a.pos[0], c.matrix);
    write_batch(a.pos[1], c.batch);
    const auto ref = reference_spmm(c.matrix, c.batch);
    write_reference(a.pos[2], ref, c.matrix.rows, c.batch.K);
    std::cout << "rows=" << c.matrix.rows << " cols=" << c.matrix.cols
              << " K=" << c.batch.K << " nnz=" << c.matrix.nnz()
              << " dtype=" << dtype_name(c.matrix.value_type)
              << " matrix_bytes=" << file_size(a.pos[0])
              << " batch_bytes=" << file_size(a.pos[1])
              << " ref_bytes=" << file_size(a.pos[2]) << "\n";
    return 0;
}

int cmd_run(const Args& a) {
    if (a.pos.size() != 3) { usage(); return 2; }
    CsrMatrix m = read_matrix(a.pos[0]);
    DenseBatch b = read_batch(a.pos[1]);
    KernelConfig cfg;
    cfg.num_threads = a.threads;
    BatchResult out;
    const RunStats st = spmm_batch(m, b, cfg, out);
    write_result(a.pos[2], out, m.rows, b.K);
    const std::size_t peak = peak_rss_bytes();
    const MemStats ms = measure_mem(m, b, file_size(a.pos[0]),
                                    file_size(a.pos[1]));
    std::cout << "elapsed_s=" << st.elapsed_seconds
              << " nnz=" << st.nnz << " K=" << b.K
              << " nnz_per_s=" << st.nnz_per_second()
              << " mac_per_s=" << st.mac_per_second()
              << " degenerate=" << out.degenerate.size()
              << " read_to_matrix_ratio=" << ms.read_to_matrix_ratio()
              << " peak_rss_bytes=" << peak
              << " peak_rss_mib=" << peak / (1024.0 * 1024.0) << "\n";
    return 0;
}

int cmd_verify(const Args& a) {
    if (a.pos.size() != 4) { usage(); return 2; }
    CsrMatrix m = read_matrix(a.pos[0]);
    DenseBatch b = read_batch(a.pos[1]);
    uint64_t rrows;
    uint32_t rK;
    const auto ref = read_reference(a.pos[2], rrows, rK);
    uint64_t orows;
    uint32_t oK;
    const BatchResult got = read_result(a.pos[3], orows, oK);
    if (rrows != m.rows || orows != m.rows || rK != b.K || oK != b.K) {
        throw std::runtime_error("dimension mismatch between inputs");
    }
    const VerifyReport rep = verify_output(m, b, got, ref);
    std::cout << std::setprecision(6)
              << "ok=" << (rep.ok ? 1 : 0)
              << " checked=" << rep.checked
              << " max_abs_err=" << rep.max_abs_err
              << " max_rel_err=" << rep.max_rel_err
              << " abs_failures=" << rep.abs_failures
              << " rel_failures=" << rep.rel_failures
              << " class_mismatches=" << rep.class_mismatches
              << " degenerate_missing=" << rep.degenerate_missing
              << " degenerate_extra=" << rep.degenerate_extra
              << " degenerate_duplicates=" << rep.degenerate_duplicates
              << "\n";
    if (!rep.first_failure.empty()) {
        std::cout << "first_failure=" << rep.first_failure << "\n";
    }
    return rep.ok ? 0 : 1;
}

int cmd_determinism(const Args& a) {
    if (a.pos.size() != 2) { usage(); return 2; }
    CsrMatrix m = read_matrix(a.pos[0]);
    DenseBatch b = read_batch(a.pos[1]);

    BatchResult base;
    {
        KernelConfig cfg;
        cfg.num_threads = 1;
        spmm_batch(m, b, cfg, base);
    }
    uint64_t mismatches = 0;
    const int thread_counts[] = {1, 2, 4, 8, 16};
    for (int t : thread_counts) {
        if (t > omp_get_max_threads()) continue;
        KernelConfig cfg;
        cfg.num_threads = t;
        BatchResult cur;
        spmm_batch(m, b, cfg, cur);
        for (std::size_t i = 0; i < base.y.size(); ++i) {
            if (cur.y[i] != base.y[i]) ++mismatches;
        }
        for (uint64_t r = 0; r < m.rows; ++r) {
            if (cur.weight_class[r] != base.weight_class[r]) {
                ++mismatches;
            }
        }
        if (cur.degenerate != base.degenerate) ++mismatches;

        // Re-submit the same batch as adjacent vector sub-batches and
        // reassemble; the stitched values must equal the whole-batch ones.
        const uint32_t cuts[] = {1, 3, 7, 13};
        uint32_t prev = 0;
        for (uint32_t cut : cuts) {
            if (cut >= b.K) continue;
            BatchResult part;
            spmm_batch_range(m, b, prev, cut, cfg, part);
            for (uint64_t r = 0; r < m.rows; ++r) {
                for (uint32_t k = prev; k < cut; ++k) {
                    if (part.y[r * (cut - prev) + (k - prev)] !=
                        base.y[r * b.K + k]) {
                        ++mismatches;
                    }
                }
            }
            prev = cut;
        }
        BatchResult tail;
        spmm_batch_range(m, b, prev, b.K, cfg, tail);
        for (uint64_t r = 0; r < m.rows; ++r) {
            for (uint32_t k = prev; k < b.K; ++k) {
                if (tail.y[r * (b.K - prev) + (k - prev)] !=
                    base.y[r * b.K + k]) {
                    ++mismatches;
                }
            }
        }
    }
    std::cout << "ok=" << (mismatches == 0 ? 1 : 0)
              << " mismatches=" << mismatches << "\n";
    return mismatches == 0 ? 0 : 1;
}

int cmd_bench(const Args& a) {
    if (a.pos.size() != 2) { usage(); return 2; }
    CsrMatrix m = read_matrix(a.pos[0]);
    DenseBatch b = read_batch(a.pos[1]);
    KernelConfig cfg;
    cfg.num_threads = a.threads;

    BatchResult out;
    for (int i = 0; i < a.warmups; ++i) spmm_batch(m, b, cfg, out);
    double best = 1e300;
    double sum = 0.0;
    for (int i = 0; i < a.iters; ++i) {
        const RunStats st = spmm_batch(m, b, cfg, out);
        best = std::min(best, st.elapsed_seconds);
        sum += st.elapsed_seconds;
    }
    const std::size_t peak = peak_rss_bytes();
    const std::size_t matrix_bytes =
        m.storage_bytes() + 0;  // resident matrix footprint
    std::cout << std::setprecision(6)
              << "threads=" << a.threads << " rows=" << m.rows
              << " nnz=" << m.nnz() << " K=" << b.K
              << " best_s=" << best << " avg_s=" << (sum / a.iters)
              << " best_nnz_per_s=" << (m.nnz() / best)
              << " peak_rss_mib=" << peak / (1024.0 * 1024.0)
              << " matrix_resident_mib="
              << matrix_bytes / (1024.0 * 1024.0) << "\n";
    return 0;
}

int cmd_run_stream(const Args& a) {
    if (a.pos.size() != 3) { usage(); return 2; }
    CsrMatrix m = read_matrix(a.pos[0]);
    DenseBatch b = read_batch(a.pos[1]);
    KernelConfig cfg;
    cfg.num_threads = a.threads;
    StreamResultWriter writer(a.pos[2], m.rows, b.K);
    const StreamResult sr = spmm_stream(
        m, b, cfg, static_cast<uint32_t>(a.tile_k),
        [&](uint32_t lo, uint32_t hi, const double* y) {
            writer.append_tile(lo, hi, y);
        });
    writer.finish(sr.weight_class, sr.degenerate);
    const std::size_t peak = peak_rss_bytes();
    const MemStats ms = measure_mem(m, b, file_size(a.pos[0]),
                                    file_size(a.pos[1]));
    std::cout << "elapsed_s=" << sr.stats.elapsed_seconds
              << " nnz=" << sr.stats.nnz << " K=" << b.K
              << " tile_k=" << a.tile_k
              << " nnz_per_s=" << sr.stats.nnz_per_second()
              << " degenerate=" << sr.degenerate.size()
              << " read_to_matrix_ratio=" << ms.read_to_matrix_ratio()
              << " peak_rss_mib=" << peak / (1024.0 * 1024.0) << "\n";
    return 0;
}

int cmd_verify_stream(const Args& a) {
    if (a.pos.size() != 4) { usage(); return 2; }
    const StreamVerifyReport rep =
        verify_stream_file(a.pos[3], a.pos[0], a.pos[1], a.pos[2]);
    std::cout << std::setprecision(6)
              << "ok=" << (rep.ok ? 1 : 0)
              << " value_mismatches=" << rep.value_mismatches
              << " max_abs_err=" << rep.max_abs_err
              << " max_rel_err=" << rep.max_rel_err
              << " class_mismatches=" << rep.class_mismatches
              << " degenerate_missing=" << rep.degenerate_missing
              << " degenerate_extra=" << rep.degenerate_extra << "\n";
    return rep.ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { usage(); return 2; }
    try {
        const Args a = parse_args(argc, argv);
        if (a.cmd == "gen") return cmd_gen(a);
        if (a.cmd == "run") return cmd_run(a);
        if (a.cmd == "verify") return cmd_verify(a);
        if (a.cmd == "determinism") return cmd_determinism(a);
        if (a.cmd == "bench") return cmd_bench(a);
        if (a.cmd == "run-stream") return cmd_run_stream(a);
        if (a.cmd == "verify-stream") return cmd_verify_stream(a);
        usage();
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}
