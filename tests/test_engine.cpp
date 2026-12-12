#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include "kb/engine.hpp"
#include "kb/generator.hpp"

using namespace kb;

namespace {

SaggarRecord rec(const std::string& station, const std::string& grade,
                 double load, const std::string& batch,
                 const std::string& saggar, double hc, Unit unit) {
    SaggarRecord r;
    r.station = station;
    r.grade = grade;
    r.loadKg = load;
    r.batch = batch;
    r.saggarId = saggar;
    r.hcRaw = hc;
    r.unit = unit;
    return r;
}

const ComboResult* findCombo(const ReviewReport& rep,
                             const std::string& station,
                             const std::string& grade) {
    for (const auto& c : rep.combos)
        if (c.station == station && c.grade == grade) return &c;
    return nullptr;
}

}  // namespace

TEST(EngineTest, RecheckDedupNeverCrossesGroup) {
    ReviewInputs in;
    in.roster = {{"W001", "G01"}, {"W002", "G01"}};
    // W001/G01 两只匣钵，S1 复检跨批次、换单位
    in.records.push_back(rec("W001", "G01", 10, "B01", "S1", 100.0, Unit::KAm));
    in.records.push_back(rec("W001", "G01", 10, "B02", "S1",
                             100.0 * kOePerKAm, Unit::Oe));
    in.records.push_back(rec("W001", "G01", 12, "B01", "S2", 110.0, Unit::KAm));
    in.records.push_back(rec("W002", "G01", 14, "B01", "S3", 200.0, Unit::KAm));
    ReviewReport rep = runReview(in);
    const ComboResult* a = findCombo(rep, "W001", "G01");
    const ComboResult* b = findCombo(rep, "W002", "G01");
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(a->n, 2);
    EXPECT_EQ(b->n, 1);
    EXPECT_EQ(b->status, ComboStatus::SingleSaggar);
    EXPECT_EQ(rep.global.n, 3);
    int sumN = 0;
    for (const auto& c : rep.combos) sumN += c.n;
    EXPECT_EQ(sumN, rep.global.n);
}

TEST(EngineTest, SpecialStatesAndNoSample) {
    ReviewInputs in;
    in.roster = {{"W001", "G01"}, {"W002", "G01"}, {"W003", "G01"},
                 {"W004", "G01"}};
    for (int k = 0; k < 5; ++k)
        in.records.push_back(rec("W001", "G01", 10, "B1",
                                 "A" + std::to_string(k),
                                 100.0 + k * 2.0, Unit::KAm));
    in.records.push_back(rec("W002", "G01", 10, "B1", "X1", 50.0, Unit::KAm));
    for (int k = 0; k < 4; ++k)
        in.records.push_back(rec("W003", "G01", 10, "B1",
                                 "Z" + std::to_string(k), 80.0, Unit::KAm));
    // W004 整轮缺样
    ReviewReport rep = runReview(in);
    EXPECT_EQ(findCombo(rep, "W001", "G01")->status, ComboStatus::Citable);
    EXPECT_EQ(findCombo(rep, "W002", "G01")->status, ComboStatus::SingleSaggar);
    EXPECT_EQ(findCombo(rep, "W003", "G01")->status, ComboStatus::ZeroSpread);
    EXPECT_EQ(findCombo(rep, "W004", "G01")->status, ComboStatus::NoSample);
    EXPECT_TRUE(std::isnan(findCombo(rep, "W002", "G01")->center));
    EXPECT_EQ(findCombo(rep, "W003", "G01")->relWidth, 0.0);
    EXPECT_EQ(rep.citableCombos() + rep.nonCitableCombos(), rep.totalCombos());
    EXPECT_EQ(rep.nonCitableCombos(), 3);
}

TEST(EngineTest, HundredFoldSizeGapKeepsOwnership) {
    ReviewInputs in;
    in.roster = {{"W001", "G01"}, {"W002", "G01"}};
    for (int k = 0; k < 500; ++k)
        in.records.push_back(rec("W001", "G01", 10, "B1",
                                 "B" + std::to_string(k),
                                 300.0 + (k % 7), Unit::KAm));
    for (int k = 0; k < 5; ++k)
        in.records.push_back(rec("W002", "G01", 10, "B1",
                                 "C" + std::to_string(k),
                                 900.0 + k * 3.0, Unit::KAm));
    ReviewReport rep = runReview(in);
    const ComboResult* big = findCombo(rep, "W001", "G01");
    const ComboResult* small = findCombo(rep, "W002", "G01");
    EXPECT_EQ(big->n, 500);
    EXPECT_EQ(small->n, 5);
    EXPECT_GE(big->n / std::max(1, small->n), 100);
    int sumN = 0;
    for (const auto& c : rep.combos) sumN += c.n;
    EXPECT_EQ(sumN, rep.global.n);
    EXPECT_GT(small->center, 800.0);  // 未被大组合读数带偏
}

TEST(EngineTest, WidthCapAndPairVerdicts) {
    GenConfig cfg;
    cfg.targetRecords = 2500;
    cfg.stations = 20;
    cfg.grades = 5;
    cfg.specialFraction = 0.15;
    cfg.noSampleFraction = 0.04;
    cfg.seed = 7;
    GeneratedData data = generateSeason(cfg);
    ReviewInputs in;
    in.records = data.records;
    in.roster = data.roster;
    ReviewReport rep = runReview(in);
    ToleranceCheck tc = checkAgainstLab(rep, data.lab);
    EXPECT_EQ(tc.allOk(), true);
    for (const auto& c : rep.combos) {
        if (c.citable() && c.weight < 0.005) {
            EXPECT_LE(c.relWidth, 3.0 * rep.global.relWidth + 1e-12);
        }
    }
    int distinctPairs = 0;
    for (const auto& p : rep.pairs)
        if (p.distinguishable) ++distinctPairs;
    EXPECT_GT(distinctPairs, 0);
}

TEST(EngineTest, IncrementalResamplingLeavesOthersUntouched) {
    GenConfig cfg;
    cfg.targetRecords = 1200;
    cfg.stations = 10;
    cfg.grades = 4;
    cfg.specialFraction = 0.2;
    cfg.noSampleFraction = 0.05;
    cfg.seed = 99;
    GeneratedData data = generateSeason(cfg);
    ReviewInputs base;
    base.records = data.records;
    base.roster = data.roster;
    ReviewReport before = runReview(base);

    // 只给清单中的两个不可引用组合补送新匣钵
    std::vector<std::pair<std::string, std::string>> targets;
    for (const auto& c : before.combos) {
        if (!c.citable()) {
            targets.emplace_back(c.station, c.grade);
            if (targets.size() == 2) break;
        }
    }
    ASSERT_EQ(targets.size(), 2u);
    auto augmented = data.records;
    long seq = 900000;
    for (const auto& [station, grade] : targets) {
        for (int k = 0; k < 6; ++k) {
            augmented.push_back(rec(station, grade, 20.0, "B99",
                                    "N" + std::to_string(++seq),
                                    250.0 + k, Unit::KAm));
        }
    }
    ReviewInputs afterIn;
    afterIn.records = augmented;
    afterIn.roster = data.roster;
    ReviewReport after = runReview(afterIn);
    ASSERT_EQ(before.combos.size(), after.combos.size());
    for (size_t i = 0; i < before.combos.size(); ++i) {
        const ComboResult& b = before.combos[i];
        const ComboResult& a = after.combos[i];
        bool touched = std::find(targets.begin(), targets.end(),
                                 std::make_pair(b.station, b.grade)) !=
                       targets.end();
        if (touched) continue;
        EXPECT_EQ(a.status, b.status);
        EXPECT_EQ(a.n, b.n);
        EXPECT_EQ(a.relWidth, b.relWidth);
        if (b.citable()) {
            EXPECT_DOUBLE_EQ(a.center, b.center);
            EXPECT_DOUBLE_EQ(a.halfWidth, b.halfWidth);
        }
    }
}

TEST(EngineTest, ResampleListCountEqualsNonCitable) {
    GenConfig cfg;
    cfg.targetRecords = 1500;
    cfg.stations = 12;
    cfg.grades = 4;
    cfg.specialFraction = 0.18;
    cfg.noSampleFraction = 0.05;
    cfg.seed = 31;
    GeneratedData data = generateSeason(cfg);
    ReviewInputs in;
    in.records = data.records;
    in.roster = data.roster;
    ReviewReport rep = runReview(in);
    int resampleRows = 0;
    for (const auto& c : rep.combos)
        if (!c.citable()) ++resampleRows;
    EXPECT_EQ(resampleRows, rep.nonCitableCombos());
}
