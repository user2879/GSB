#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include "kb/engine.hpp"
#include "kb/generator.hpp"
#include "kb/report.hpp"
#include <sstream>

using namespace kb;

namespace {

double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    size_t m = v.size() / 2;
    if (v.size() % 2) return v[m];
    return 0.5 * (v[m - 1] + v[m]);
}

}  // namespace

TEST(AcceptanceTest, FullScale5000x350) {
    GenConfig cfg;
    cfg.targetRecords = 5000;
    cfg.stations = 35;
    cfg.grades = 10;  // 350 组合
    cfg.specialFraction = 0.15;
    cfg.noSampleFraction = 0.03;
    cfg.recheckRate = 0.08;
    cfg.oeRate = 0.5;
    cfg.seed = 20261212;
    GeneratedData data = generateSeason(cfg);
    EXPECT_GE(static_cast<int>(data.records.size()), 5000);
    EXPECT_EQ(static_cast<int>(data.roster.size()), 350);

    ReviewInputs in;
    in.records = data.records;
    in.roster = data.roster;

    auto t0 = std::chrono::steady_clock::now();
    ReviewReport rep = runReview(in);
    auto t1 = std::chrono::steady_clock::now();
    double seconds = std::chrono::duration<double>(t1 - t0).count();
    EXPECT_LT(seconds, 15.0);  // 远低于 25s 限额，落在更优内存/时间组合内

    // 要求 1：中心偏差 ≤2%、有效匣钵数完全相等
    ToleranceCheck tc = checkAgainstLab(rep, data.lab, 0.02);
    EXPECT_EQ(tc.centerMismatchCombo, 0);
    EXPECT_EQ(tc.centerMismatchGlobal, 0);
    EXPECT_EQ(tc.countMismatch, 0);
    EXPECT_EQ(tc.statusMismatch, 0);
    EXPECT_EQ(tc.pairMismatch, 0);
    EXPECT_EQ(tc.widthCapViolation, 0);

    // 要求 2：组合有效匣钵数之和 = 全区总数，不丢记录
    int sumN = 0;
    for (const auto& c : rep.combos) sumN += c.n;
    EXPECT_EQ(sumN, rep.global.n);
    EXPECT_EQ(rep.global.n, data.lab.global.n);

    // 要求 3：可引用 + 不可引用 = 组合总数；专门状态逐条一致
    EXPECT_EQ(rep.citableCombos() + rep.nonCitableCombos(),
              rep.totalCombos());
    EXPECT_EQ(rep.totalCombos(), 350);
    int single = 0, zero = 0, none = 0;
    for (const auto& c : rep.combos) {
        if (c.status == ComboStatus::SingleSaggar) ++single;
        if (c.status == ComboStatus::ZeroSpread) ++zero;
        if (c.status == ComboStatus::NoSample) ++none;
    }
    EXPECT_GT(single, 0);
    EXPECT_GT(zero, 0);
    EXPECT_GT(none, 0);

    // 要求 4：宽度中位数不超过核定宽度的 1.25 倍
    std::vector<double> ratios;
    for (const auto& c : rep.combos) {
        if (!c.citable()) continue;
        for (const auto& e : data.lab.combos) {
            if (e.station == c.station && e.grade == c.grade) {
                if (e.width > 0.0) ratios.push_back(c.relWidth / e.width);
                break;
            }
        }
    }
    EXPECT_GT(ratios.size(), 0u);
    EXPECT_LE(median(ratios), 1.25);
    EXPECT_GE(median(ratios), 0.9);

    // 要求 7：小占比组合宽度 ≤ 全区宽度 3 倍
    for (const auto& c : rep.combos) {
        if (c.citable() && c.weight < 0.005) {
            EXPECT_LE(c.relWidth, 3.0 * rep.global.relWidth + 1e-12);
        }
    }

    // 要求 8：补样清单条目数 = 不可引用组合数，且含权重与原因类别
    std::string text = renderReport(rep);
    int resampleRows = 0;
    bool inResample = false;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.find("SECTION=RESAMPLE") != std::string::npos) {
            inResample = true;
            continue;
        }
        if (line.find("SECTION=") != std::string::npos &&
            line.find("RESAMPLE") == std::string::npos)
            inResample = false;
        if (inResample && !line.empty() && line[0] != '#' &&
            line.rfind("station|", 0) != 0)
            ++resampleRows;
    }
    EXPECT_EQ(resampleRows, rep.nonCitableCombos());
}

TEST(AcceptanceTest, SmallSeasonAt800Records) {
    GenConfig cfg;
    cfg.targetRecords = 800;
    cfg.stations = 8;
    cfg.grades = 5;
    cfg.specialFraction = 0.15;
    cfg.noSampleFraction = 0.05;
    cfg.seed = 555;
    GeneratedData data = generateSeason(cfg);
    EXPECT_GE(static_cast<int>(data.records.size()), 800);
    EXPECT_LE(static_cast<int>(data.records.size()), 1000);
    ReviewInputs in;
    in.records = data.records;
    in.roster = data.roster;
    ReviewReport rep = runReview(in);
    ToleranceCheck tc = checkAgainstLab(rep, data.lab);
    EXPECT_TRUE(tc.allOk());
    int sumN = 0;
    for (const auto& c : rep.combos) sumN += c.n;
    EXPECT_EQ(sumN, rep.global.n);
}

TEST(AcceptanceTest, ReportRoundTripAndWeightSum) {
    GenConfig cfg;
    cfg.targetRecords = 1000;
    cfg.stations = 6;
    cfg.grades = 4;
    cfg.seed = 8;
    GeneratedData data = generateSeason(cfg);
    ReviewInputs in;
    in.records = data.records;
    in.roster = data.roster;
    ReviewReport rep = runReview(in);
    std::string text = renderReport(rep);
    EXPECT_NE(text.find("SECTION=RESAMPLE"), std::string::npos);
    EXPECT_NE(text.find("SECTION=WEIGHT_SUMMARY"), std::string::npos);
    double weightSum = 0.0;
    for (const auto& c : rep.combos) weightSum += c.weight;
    EXPECT_NEAR(weightSum, 1.0, 1e-12);
    std::string path =
        std::string(::testing::TempDir()) + "/kb_report.txt";
    writeReport(path, rep);
    LabFile lab = parseLabFile(path);
    EXPECT_EQ(lab.combos.size(), rep.combos.size());
    EXPECT_EQ(lab.global.n, rep.global.n);
}
