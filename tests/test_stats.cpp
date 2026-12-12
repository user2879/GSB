#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "kb/stats.hpp"

using namespace kb;

TEST(StatsTest, UnitConversionExact) {
    EXPECT_NEAR(toKAm(1.0, Unit::KAm), 1.0, 1e-15);
    // 1 Oe = 1000/(4*pi) A/m = 1/(4*pi/10) kA/m
    EXPECT_NEAR(toKAm(kOePerKAm, Unit::Oe), 1.0, 1e-15);
    EXPECT_NEAR(kOePerKAm, 1.2566370614359172, 1e-12);
}

TEST(StatsTest, TQuantileTableValues) {
    EXPECT_NEAR(tQuantile90(1), 6.313751515, 1e-6);
    EXPECT_NEAR(tQuantile90(2), 2.919985580, 1e-6);
    EXPECT_NEAR(tQuantile90(5), 2.015048373, 1e-6);
    EXPECT_NEAR(tQuantile90(10), 1.812461123, 1e-6);
    EXPECT_NEAR(tQuantile90(30), 1.697260887, 1e-6);
    EXPECT_NEAR(tQuantile90(100), 1.660234326, 1e-6);
    EXPECT_NEAR(tQuantile90(1000), 1.646378612, 1e-6);
}

TEST(StatsTest, NormalQuantileKnown) {
    EXPECT_NEAR(normalQuantile(0.5), 0.0, 1e-12);
    EXPECT_NEAR(normalQuantile(0.95), 1.644853627, 1e-7);
    EXPECT_NEAR(normalQuantile(0.975), 1.959963985, 1e-7);
    EXPECT_NEAR(normalQuantile(0.025), -1.959963985, 1e-7);
}

TEST(StatsTest, Estimate90Basic) {
    std::vector<double> v = {10.0, 12.0, 11.0, 13.0, 9.0};
    ComboEstimate e = estimate90(v);
    EXPECT_EQ(e.n, 5);
    EXPECT_NEAR(e.mean, 11.0, 1e-12);
    double sd = std::sqrt(2.5);
    double expectedHalf = tQuantile90(4) * sd / std::sqrt(5.0);
    EXPECT_NEAR(e.sampleSd, sd, 1e-12);
    EXPECT_NEAR(e.halfWidth, expectedHalf, 1e-12);
}

TEST(StatsTest, Estimate90SpecialCases) {
    ComboEstimate one = estimate90({7.5});
    EXPECT_EQ(one.n, 1);
    EXPECT_EQ(one.halfWidth, 0.0);
    ComboEstimate flat = estimate90({3.0, 3.0, 3.0, 3.0});
    EXPECT_EQ(flat.n, 4);
    EXPECT_EQ(flat.sampleSd, 0.0);
    EXPECT_EQ(flat.halfWidth, 0.0);
    ComboEstimate empty = estimate90({});
    EXPECT_EQ(empty.n, 0);
}

TEST(StatsTest, StatusNamesRoundTrip) {
    for (ComboStatus s : {ComboStatus::Citable, ComboStatus::SingleSaggar,
                          ComboStatus::ZeroSpread, ComboStatus::NoSample}) {
        ComboStatus back;
        ASSERT_TRUE(parseStatus(statusName(s), back));
        EXPECT_EQ(back, s);
    }
}
