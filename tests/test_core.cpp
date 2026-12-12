#include "cosmic/cosmic.hpp"

#include <gtest/gtest.h>

#include <cmath>

using namespace cosmic;

TEST(TimeParsing, NumericAndIsoSeconds) {
    ParsedTime a = parse_time("1000.25");
    ASSERT_TRUE(a.ok);
    EXPECT_TRUE(a.fractional);
    EXPECT_EQ(a.ns, 1000250000000LL);

    ParsedTime b = parse_time("1970-01-01T00:16:40Z");
    ASSERT_TRUE(b.ok);
    EXPECT_FALSE(b.fractional);
    EXPECT_EQ(b.ns, 1000000000000LL);

    ParsedTime c = parse_time("1970-01-01T08:16:40+08:00");
    ASSERT_TRUE(c.ok);
    EXPECT_EQ(c.ns, 1000000000000LL);
}

TEST(Ownership, NarrowWindowWinsAndContainerKeepsRemainder) {
    std::vector<WindowResult> windows(3);
    windows[0].id = "outer";
    windows[0].start_ns = 0;
    windows[0].end_ns = 100 * kNsPerSecond;
    windows[0].interval_seconds = 100;
    windows[1].id = "inner";
    windows[1].start_ns = 20 * kNsPerSecond;
    windows[1].end_ns = 40 * kNsPerSecond;
    windows[1].interval_seconds = 20;
    windows[2].id = "other";
    windows[2].start_ns = 80 * kNsPerSecond;
    windows[2].end_ns = 120 * kNsPerSecond;
    windows[2].interval_seconds = 40;

    std::size_t pairs = 0, segments = 0;
    std::vector<std::string> errors;
    auto owned = compute_ownership({0, 1, 2}, windows, pairs, segments, errors);
    ASSERT_TRUE(errors.empty());
    EXPECT_EQ(pairs, 2u);
    std::size_t owner = 999;
    ASSERT_TRUE(contains_time(owned, 25 * kNsPerSecond, owner));
    EXPECT_EQ(owner, 1u);
    ASSERT_TRUE(contains_time(owned, 10 * kNsPerSecond, owner));
    EXPECT_EQ(owner, 0u);
    ASSERT_TRUE(contains_time(owned, 90 * kNsPerSecond, owner));
    EXPECT_EQ(owner, 2u);
}

TEST(PoissonInterval, ZeroAndOneEventAreExplicit) {
    auto zero = poisson_rate_interval(0, 100.0);
    EXPECT_DOUBLE_EQ(zero.first, 0.0);
    EXPECT_GT(zero.second, 0.0);

    auto one = poisson_rate_interval(1, 100.0);
    EXPECT_GT(one.first, 0.0);
    EXPECT_GT(one.second, one.first);
}

TEST(ReferenceMath, RelativeDeviationHandlesZero) {
    EXPECT_DOUBLE_EQ(relative_difference(0.0, 0.0), 0.0);
    EXPECT_NEAR(relative_difference(1.01, 1.0), 0.01, 1e-9);
}
