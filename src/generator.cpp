#include "gsb/generator.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace gsb {

namespace {

class Rng {
public:
    explicit Rng(uint64_t seed) : e_(seed) {}
    uint64_t u64() { return e_(); }
    // Uniform integer in [lo, hi].
    uint32_t between(uint32_t lo, uint32_t hi) {
        std::uniform_int_distribution<uint32_t> d(lo, hi);
        return d(e_);
    }
    // Uniform double in [0, 1).
    double unit() {
        std::uniform_real_distribution<double> d(0.0, 1.0);
        return d(e_);
    }
    // Signed value with magnitude spanning 1e-8 .. 1e8.
    double wide_value() {
        const double exp10 = -8.0 + 16.0 * unit();
        const double mag = std::pow(10.0, exp10) * (0.5 + unit());
        return (unit() < 0.5 ? -1.0 : 1.0) * mag;
    }

private:
    std::mt19937_64 e_;
};

// Pick `nnz` distinct bone ids from [0, cols), returned sorted.
std::vector<uint32_t> pick_bones(Rng& rng, uint32_t cols, int nnz) {
    std::unordered_set<uint32_t> chosen;
    chosen.reserve(static_cast<std::size_t>(nnz) * 2);
    while (chosen.size() < static_cast<std::size_t>(nnz)) {
        chosen.insert(rng.between(0, cols - 1));
    }
    std::vector<uint32_t> out(chosen.begin(), chosen.end());
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace

Corpus generate_corpus(const GenConfig& cfg) {
    if (cfg.max_nnz < cfg.min_nnz || cfg.min_nnz < 1 ||
        static_cast<uint32_t>(cfg.max_nnz) > cfg.cols) {
        throw std::invalid_argument(
            "invalid nnz range: require 1 <= min <= max <= cols");
    }
    Rng rng(cfg.seed);
    Corpus c;
    CsrMatrix& m = c.matrix;
    m.rows = cfg.rows;
    m.cols = cfg.cols;
    m.value_type = cfg.f32_values ? DType::kF32 : DType::kF64;
    m.row_ptr.assign(cfg.rows + 1, 0);

    const uint64_t long_rows =
        cfg.skewed
            ? static_cast<uint64_t>(cfg.skew_fraction *
                                    static_cast<double>(cfg.rows))
            : 0;
    // Long rows need at least 48 non-zeros by definition; when the caller
    // caps max_nnz below 48, lower the long-row threshold accordingly so the
    // requested range stays internally consistent.
    const int long_threshold =
        std::min(48, std::max(cfg.min_nnz, cfg.max_nnz));

    std::vector<double> weights;
    for (uint64_t r = 0; r < cfg.rows; ++r) {
        int nnz;
        if (cfg.skewed && r < long_rows && cfg.max_nnz >= long_threshold) {
            nnz = static_cast<int>(rng.between(long_threshold,
                                                cfg.max_nnz));
        } else {
            nnz = static_cast<int>(rng.between(cfg.min_nnz, cfg.max_nnz));
        }
        const std::vector<uint32_t> bones = pick_bones(rng, cfg.cols, nnz);

        weights.resize(nnz);
        const bool dominant = rng.unit() < 0.5;
        if (dominant) {
            // One bone clearly dominates (share >= 0.8 after normalization).
            const double lead = 0.8 + 0.18 * rng.unit();
            weights[0] = lead;
            double rest = 0.0;
            for (int i = 1; i < nnz; ++i) {
                weights[i] = rng.unit();
                rest += weights[i];
            }
            const double scale = (1.0 - lead) / (rest > 0 ? rest : 1.0);
            for (int i = 1; i < nnz; ++i) weights[i] *= scale;
        } else {
            double sum = 0.0;
            for (int i = 0; i < nnz; ++i) {
                weights[i] = 0.05 + rng.unit();
                sum += weights[i];
            }
            for (int i = 0; i < nnz; ++i) weights[i] /= sum;
        }

        for (int i = 0; i < nnz; ++i) {
            m.col_idx.push_back(bones[i]);
            if (m.value_type == DType::kF32) {
                m.val_f32.push_back(static_cast<float>(weights[i]));
            } else {
                m.val_f64.push_back(weights[i]);
            }
        }
        m.row_ptr[r + 1] = m.col_idx.size();
    }

    DenseBatch& b = c.batch;
    b.rows = cfg.cols;
    b.K = cfg.K;
    b.value_type = m.value_type;
    const std::size_t n = static_cast<std::size_t>(cfg.cols) * cfg.K;
    if (b.value_type == DType::kF32) {
        b.x_f32.assign(n, 0.0f);
    } else {
        b.x_f64.assign(n, 0.0);
    }
    auto set_x = [&](uint32_t bone, uint32_t k, double v) {
        const std::size_t idx = static_cast<std::size_t>(bone) * cfg.K + k;
        if (b.value_type == DType::kF32) {
            b.x_f32[idx] = static_cast<float>(v);
        } else {
            b.x_f64[idx] = v;
        }
    };

    for (uint32_t k = 0; k < cfg.K; ++k) {
        if (static_cast<int>(k) < cfg.zero_vectors) {
            continue;  // all-zero vector
        }
        if (static_cast<int>(k) < cfg.zero_vectors + cfg.single_vectors) {
            set_x(rng.between(0, cfg.cols - 1), k, rng.wide_value());
            continue;
        }
        for (uint32_t bone = 0; bone < cfg.cols; ++bone) {
            // Mix of wide-magnitude and ordinary entries.
            const double v =
                rng.unit() < 0.35 ? rng.wide_value()
                                  : (rng.unit() < 0.5 ? rng.unit()
                                                      : -rng.unit());
            set_x(bone, k, v);
        }
    }
    return c;
}

}  // namespace gsb
