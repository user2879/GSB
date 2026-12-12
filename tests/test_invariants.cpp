#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "kb/engine.hpp"
#include "kb/generator.hpp"
#include "kb/stats.hpp"

using namespace kb;

namespace {

class TestRng {
public:
    explicit TestRng(uint64_t seed) : state_(seed) {}
    uint64_t nextU64() {
        uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    double uniform01() {
        return static_cast<double>(nextU64() >> 11) * 0x1.0p-53;
    }
    double normal(double mean, double sd) {
        if (haveSpare_) {
            haveSpare_ = false;
            return mean + sd * spare_;
        }
        double u1 = 0.0;
        while (u1 <= 1e-12) u1 = uniform01();
        double u2 = uniform01();
        double mag = std::sqrt(-2.0 * std::log(u1));
        spare_ = mag * std::sin(2.0 * M_PI * u2);
        haveSpare_ = true;
        return mean + sd * mag * std::cos(2.0 * M_PI * u2);
    }

private:
    uint64_t state_;
    double spare_ = 0.0;
    bool haveSpare_ = false;
};

// 保留每只匣钵首次出现的行，并按每个组合内出现顺序取前 keep(n)=ceil(n*k) 只
std::vector<SaggarRecord> firstUniqueSubsample(
    const std::vector<SaggarRecord>& records, double k) {
    std::unordered_set<std::string> seen;
    std::unordered_map<std::string, int> kept;
    std::unordered_map<std::string, int> total;
    std::vector<SaggarRecord> out;
    // 先统计每个组合去重匣钵总数
    for (const auto& r : records) {
        std::string key = makeComboKey(r.station, r.grade);
        if (seen.insert(r.saggarId).second) ++total[key];
    }
    std::unordered_map<std::string, int> cap;
    for (const auto& [key, n] : total)
        cap[key] = std::max(1, static_cast<int>(std::ceil(n * k)));
    seen.clear();
    for (const auto& r : records) {
        std::string key = makeComboKey(r.station, r.grade);
        if (!seen.insert(r.saggarId).second) continue;
        int used = kept[key]++;
        if (used < cap[key]) out.push_back(r);
    }
    return out;
}

}  // namespace

TEST(InvariantsTest, UnitNormalizationDoesNotMoveCenter) {
    GenConfig cfg;
    cfg.targetRecords = 1500;
    cfg.stations = 12;
    cfg.grades = 4;
    cfg.oeRate = 0.5;
    cfg.seed = 42;
    GeneratedData data = generateSeason(cfg);

    auto flipAll = [&](Unit unit) {
        auto rows = data.records;
        for (auto& r : rows) {
            double v = toKAm(r.hcRaw, r.unit);
            r.unit = unit;
            r.hcRaw = unit == Unit::Oe ? v * kOePerKAm : v;
        }
        ReviewInputs in;
        in.records = rows;
        in.roster = data.roster;
        return runReview(in);
    };
    ReviewReport allKam = flipAll(Unit::KAm);
    ReviewReport allOe = flipAll(Unit::Oe);
    ASSERT_EQ(allKam.combos.size(), allOe.combos.size());
    for (size_t i = 0; i < allKam.combos.size(); ++i) {
        const auto& a = allKam.combos[i];
        const auto& b = allOe.combos[i];
        EXPECT_EQ(a.status, b.status);
        EXPECT_EQ(a.n, b.n);
        if (a.citable()) {
            double denom = std::fabs(a.center) > 1e-12 ? std::fabs(a.center) : 1.0;
            EXPECT_LE(std::fabs(a.center - b.center) / denom, 1e-9);
            EXPECT_LE(std::fabs(a.relWidth - b.relWidth) / denom, 1e-9);
        }
    }
    EXPECT_LE(std::fabs(allKam.global.center - allOe.global.center) /
                  std::fabs(allKam.global.center),
              1e-9);
}

TEST(InvariantsTest, ScalingKeepsVerdictsAndOwnership) {
    GenConfig cfg;
    cfg.targetRecords = 2600;
    cfg.stations = 20;
    cfg.grades = 5;
    cfg.minNForSubsample = 15;  // 保证 k=0.2 后仍 >=3
    cfg.seed = 1234;
    GeneratedData data = generateSeason(cfg);
    ReviewInputs baseIn;
    baseIn.records = data.records;
    baseIn.roster = data.roster;
    ReviewReport base = runReview(baseIn);

    for (int k : {2, 3, 5}) {
        // 整数倍复制：每个去重匣钵复制 k 次（等价于整体权重同比例缩放）
        std::unordered_set<std::string> seen;
        std::vector<SaggarRecord> uniq;
        for (const auto& r : data.records)
            if (seen.insert(r.saggarId).second) uniq.push_back(r);
        std::vector<SaggarRecord> rows;
        rows.reserve(uniq.size() * k);
        long newSeq = 500000;
        for (const auto& r : uniq) {
            rows.push_back(r);
            for (int copy = 1; copy < k; ++copy) {
                // 等比例扩样：同分布的新匣钵（新编号），权重归属不变
                SaggarRecord dup = r;
                dup.saggarId = "K" + std::to_string(++newSeq);
                dup.batch = r.batch + "X" + std::to_string(copy);
                rows.push_back(dup);
            }
        }
        ReviewInputs in;
        in.records = rows;
        in.roster = data.roster;
        ReviewReport scaled = runReview(in);
        ASSERT_EQ(scaled.combos.size(), base.combos.size());
        for (size_t i = 0; i < base.combos.size(); ++i) {
            if (base.combos[i].status == ComboStatus::SingleSaggar)
                continue;  // 单匣钵组合扩样后自然转可引用，属预期
            EXPECT_EQ(scaled.combos[i].status, base.combos[i].status);
            EXPECT_EQ(scaled.combos[i].n, base.combos[i].n * k);
            EXPECT_NEAR(scaled.combos[i].weight, base.combos[i].weight, 1e-12);
            if (base.combos[i].citable()) {
                // 复制匣钵读数相同：均值不变，t 区间随 1/sqrt(n) 与 t(df) 收窄
                EXPECT_NEAR(scaled.combos[i].center, base.combos[i].center,
                            1e-9 * std::fabs(base.combos[i].center));
                double widthRatio = scaled.combos[i].relWidth /
                                    base.combos[i].relWidth;
                EXPECT_LT(widthRatio, 1.0);
                EXPECT_NEAR(widthRatio, 1.0 / std::sqrt(k), 0.12);
            }
        }
        EXPECT_EQ(scaled.global.n, base.global.n * k);
    }

    for (double k : {0.5, 0.2}) {
        std::vector<SaggarRecord> rows =
            firstUniqueSubsample(data.records, k);
        ReviewInputs in;
        in.records = rows;
        in.roster = data.roster;
        ReviewReport scaled = runReview(in);
        ASSERT_EQ(scaled.combos.size(), base.combos.size());
        int citableFlip = 0;   // 可引用性大类翻转必须为 0
        int reasonFlip = 0;    // 仍有 >=2 样点时，专门原因子类须保持
        for (size_t i = 0; i < base.combos.size(); ++i) {
            if (scaled.combos[i].citable() != base.combos[i].citable())
                ++citableFlip;
            if (scaled.combos[i].n >= 2 &&
                scaled.combos[i].status != base.combos[i].status)
                ++reasonFlip;
        }
        EXPECT_EQ(citableFlip, 0);
        EXPECT_EQ(reasonFlip, 0);
        for (size_t i = 0; i < base.combos.size(); ++i) {
            if (base.combos[i].citable()) {
                EXPECT_NEAR(scaled.combos[i].weight, base.combos[i].weight,
                            2.0 * (1.0 - k) + 2e-3);
            }
        }
    }
}

TEST(InvariantsTest, Nominal90IntervalCoverage) {
    // 名义 90% t 区间对正态总体的实际覆盖率应落在 88%-96%
    for (int n : {5, 15, 40}) {
        const int reps = 1500;
        TestRng rng(static_cast<uint64_t>(9000 + n));
        int hits = 0;
        for (int t = 0; t < reps; ++t) {
            std::vector<double> v(n);
            for (auto& x : v) x = rng.normal(100.0, 12.0);
            ComboEstimate e = estimate90(v);
            if (100.0 >= e.mean - e.halfWidth &&
                100.0 <= e.mean + e.halfWidth)
                ++hits;
        }
        double coverage = static_cast<double>(hits) / reps;
        EXPECT_GE(coverage, 0.88);
        EXPECT_LE(coverage, 0.96);
    }
}

TEST(InvariantsTest, GlobalPoolCoverage) {
    const int reps = 600;
    const int n = 800;
    TestRng rng(777);
    int hits = 0;
    for (int t = 0; t < reps; ++t) {
        std::vector<double> v(n);
        for (auto& x : v) x = rng.normal(500.0, 60.0);
        ComboEstimate e = estimate90(v);
        if (500.0 >= e.mean - e.halfWidth && 500.0 <= e.mean + e.halfWidth)
            ++hits;
    }
    double coverage = static_cast<double>(hits) / reps;
    EXPECT_GE(coverage, 0.88);
    EXPECT_LE(coverage, 0.96);
}
