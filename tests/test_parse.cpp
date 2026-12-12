#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <string>

#include "kb/generator.hpp"
#include "kb/parse.hpp"

using namespace kb;

namespace {
std::string tmpPath(const std::string& name) {
    return std::string(::testing::TempDir()) + "/" + name;
}
}  // namespace

TEST(ParseTest, RecordsRoundTripMixedUnits) {
    GenConfig cfg;
    cfg.targetRecords = 300;
    cfg.stations = 4;
    cfg.grades = 3;
    cfg.specialFraction = 0.2;
    cfg.noSampleFraction = 0.1;
    cfg.seed = 11;
    GeneratedData data = generateSeason(cfg);
    std::string p = tmpPath("rec.txt");
    writeRecords(p, data.records);
    auto parsed = parseRecords(p);
    ASSERT_EQ(parsed.size(), data.records.size());
    bool sawOe = false, sawKam = false;
    for (size_t i = 0; i < parsed.size(); ++i) {
        EXPECT_EQ(parsed[i].saggarId, data.records[i].saggarId);
        EXPECT_EQ(parsed[i].station, data.records[i].station);
        EXPECT_EQ(parsed[i].unit, data.records[i].unit);
        EXPECT_NEAR(parsed[i].hcRaw, data.records[i].hcRaw, 1e-12);
        sawOe = sawOe || parsed[i].unit == Unit::Oe;
        sawKam = sawKam || parsed[i].unit == Unit::KAm;
    }
    EXPECT_TRUE(sawOe);
    EXPECT_TRUE(sawKam);
}

TEST(ParseTest, LabAndRosterRoundTrip) {
    GenConfig cfg;
    cfg.targetRecords = 400;
    cfg.stations = 4;
    cfg.grades = 4;
    cfg.seed = 23;
    GeneratedData data = generateSeason(cfg);
    std::string lp = tmpPath("lab.txt");
    std::string rp = tmpPath("roster.txt");
    writeLabFile(lp, data.lab);
    writeRoster(rp, data.roster);
    LabFile lab = parseLabFile(lp);
    auto roster = parseRoster(rp);
    ASSERT_EQ(lab.combos.size(), data.lab.combos.size());
    ASSERT_EQ(roster.size(), data.roster.size());
    EXPECT_EQ(lab.global.n, data.lab.global.n);
    EXPECT_EQ(lab.pairVerdicts.size(), data.lab.pairVerdicts.size());
    int citable = 0;
    for (const auto& e : lab.combos)
        if (e.status == ComboStatus::Citable) ++citable;
    EXPECT_GT(citable, 0);
}

TEST(ParseTest, RejectsBadHeader) {
    std::string p = tmpPath("bad.txt");
    std::ofstream out(p);
    out << "wrong|headers\n";
    out.close();
    EXPECT_THROW(parseRecords(p), std::runtime_error);
}
