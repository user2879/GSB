#include "strain_screen/engine.h"
#include "strain_screen/tsv_io.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

namespace {

using strain_screen::CardinalitySide;
using strain_screen::Interval;
using strain_screen::ScreenOptions;
using strain_screen::ScreeningEngine;
using strain_screen::Strain;
using strain_screen::StrainStatus;
using strain_screen::StrandPolicy;
using strain_screen::TargetSet;

Interval interval(std::int64_t start, std::int64_t end, std::string id,
                  char strand = '.') {
    Interval value;
    value.start = start;
    value.end = end;
    value.strand = strand;
    value.id = std::move(id);
    return value;
}

TargetSet target_set(std::string medium = "MEA") {
    TargetSet value;
    value.medium = std::move(medium);
    value.condition_version = "MEA-2026.1";
    value.target_version = "MEA-TARGET-r7";
    value.intervals = {
        interval(100, 200, "T02"),
        interval(300, 400, "T01"),
        interval(600, 700, "T03"),
    };
    return value;
}

Strain strain(std::string id,
              std::vector<Interval> intervals,
              std::string medium = "MEA") {
    Strain value;
    value.id = std::move(id);
    value.medium = std::move(medium);
    value.intervals = std::move(intervals);
    return value;
}

std::filesystem::path temp_dir(const std::string& name) {
    const auto path = std::filesystem::temp_directory_path() /
                      ("strain_screen_test_" + name + "_" + std::to_string(::getpid()));
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
    return path;
}

void write_file(const std::filesystem::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good()) << path;
    out << content;
}

TEST(EngineTest, EmptyStrainIsPreservedAndClassified) {
    ScreeningEngine engine({target_set()});
    const auto result = engine.screen(strain("EMPTY", {}));
    EXPECT_EQ(result.strain_id, "EMPTY");
    EXPECT_EQ(result.status, StrainStatus::kEmptyIntervals);
    EXPECT_EQ(result.intersection_cardinality, 0U);
    EXPECT_TRUE(result.candidate_target_ids.empty());
    EXPECT_TRUE(result.target_condition_found);
}

TEST(EngineTest, SingleIntervalKeepsExplicitStatus) {
    ScreeningEngine engine({target_set()});
    const auto result = engine.screen(strain("SINGLE", {interval(150, 160, "G1")}));
    EXPECT_EQ(result.status, StrainStatus::kSingleInterval);
    ASSERT_EQ(result.intersection_cardinality, 1U);
    EXPECT_EQ(result.candidate_target_ids, std::vector<std::string>({"T02"}));
    EXPECT_EQ(result.candidate_interval_ids, std::vector<std::string>({"G1"}));
}

TEST(EngineTest, WholeSegmentDuplicatesDoNotInflateTargetCardinality) {
    ScreeningEngine engine({target_set()});
    const auto result = engine.screen(strain("DUP", {
        interval(100, 200, "G1"),
        interval(100, 200, "G2"),
        interval(100, 200, "G3"),
    }));
    EXPECT_EQ(result.status, StrainStatus::kAllDuplicateIntervals);
    EXPECT_EQ(result.registered_interval_count, 3U);
    EXPECT_EQ(result.unique_interval_count, 1U);
    EXPECT_EQ(result.intersection_cardinality, 1U);
    EXPECT_EQ(result.target_candidate_count, 1U);
    EXPECT_EQ(result.interval_candidate_count, 3U);
    EXPECT_EQ(result.candidate_interval_ids,
              std::vector<std::string>({"G1", "G2", "G3"}));
}

TEST(EngineTest, StrainSideCardinalityIsAvailableExplicitly) {
    ScreeningEngine engine({target_set()},
                           ScreenOptions{StrandPolicy::kAny, CardinalitySide::kStrain});
    const auto result = engine.screen(strain("DUP", {
        interval(100, 200, "G1"),
        interval(100, 200, "G2"),
        interval(100, 200, "G3"),
    }));
    EXPECT_EQ(result.intersection_cardinality, 3U);
    EXPECT_EQ(result.target_candidate_count, 1U);
    EXPECT_EQ(result.interval_candidate_count, 3U);
}

TEST(EngineTest, ClosedCoordinatesHitAtOneSharedEndpoint) {
    TargetSet targets = target_set();
    targets.intervals = {interval(100, 200, "T1")};
    ScreeningEngine engine({targets});
    const auto result = engine.screen(strain("EDGE", {interval(200, 300, "G1")}));
    EXPECT_EQ(result.intersection_cardinality, 1U);

    const auto gap = engine.screen(strain("GAP", {interval(201, 300, "G1")}));
    EXPECT_EQ(gap.intersection_cardinality, 0U);
}

TEST(EngineTest, DuplicateTargetIdentifiersCountOnce) {
    TargetSet targets = target_set();
    targets.intervals = {
        interval(100, 200, "T-DUP"),
        interval(120, 180, "T-DUP"),
        interval(300, 400, "T-OTHER"),
    };
    ScreeningEngine engine({targets});
    const auto result = engine.screen(strain("S", {interval(130, 350, "G1")}));
    EXPECT_EQ(result.intersection_cardinality, 2U);
    EXPECT_EQ(result.candidate_target_ids,
              std::vector<std::string>({"T-DUP", "T-OTHER"}));
}

TEST(EngineTest, StrandPoliciesAreExplicit) {
    TargetSet targets = target_set();
    targets.intervals = {interval(100, 200, "TP", '+'), interval(300, 400, "TM", '-')};
    const Strain value = strain("S", {
        interval(110, 120, "GP", '+'),
        interval(310, 320, "GM", '-'),
    });

    ScreeningEngine any({targets}, ScreenOptions{StrandPolicy::kAny, CardinalitySide::kTarget});
    EXPECT_EQ(any.screen(value).intersection_cardinality, 2U);

    ScreeningEngine same({targets}, ScreenOptions{StrandPolicy::kSame, CardinalitySide::kTarget});
    EXPECT_EQ(same.screen(value).intersection_cardinality, 2U);

    ScreeningEngine opposite(
        {targets}, ScreenOptions{StrandPolicy::kOpposite, CardinalitySide::kTarget});
    EXPECT_EQ(opposite.screen(value).intersection_cardinality, 0U);
}

TEST(EngineTest, ResultsRankByCardinalityThenStrainId) {
    ScreeningEngine engine({target_set()});
    const std::vector<Strain> strains = {
        strain("B", {interval(100, 110, "B1")}),
        strain("A", {interval(100, 110, "A1")}),
        strain("C", {interval(100, 110, "C1"), interval(300, 310, "C2")}),
    };
    const auto results = engine.screen_batch(strains);
    ASSERT_EQ(results.size(), 3U);
    EXPECT_EQ(results[0].strain_id, "C");
    EXPECT_EQ(results[1].strain_id, "A");
    EXPECT_EQ(results[2].strain_id, "B");
}

TEST(EngineTest, MissingConditionIsNotSilentlySkipped) {
    ScreeningEngine engine({target_set("MEA")});
    const auto result = engine.screen(strain("UNKNOWN", {interval(100, 110, "G1")}, "PDA"));
    EXPECT_EQ(result.status, StrainStatus::kSingleInterval);
    EXPECT_FALSE(result.target_condition_found);
    EXPECT_EQ(result.intersection_cardinality, 0U);
}

TEST(EngineTest, InputOrderDoesNotChangePerStrainContent) {
    ScreeningEngine engine({target_set()});
    const std::vector<Strain> forward = {
        strain("A", {interval(100, 110, "A1"), interval(600, 610, "A2")}),
        strain("B", {interval(300, 310, "B1")}),
    };
    const std::vector<Strain> reverse = {forward[1], forward[0]};
    const auto first = engine.screen_batch(forward);
    const auto second = engine.screen_batch(reverse);
    ASSERT_EQ(first.size(), second.size());
    for (std::size_t i = 0; i < first.size(); ++i) {
        EXPECT_EQ(first[i].strain_id, second[i].strain_id);
        EXPECT_EQ(first[i].status, second[i].status);
        EXPECT_EQ(first[i].intersection_cardinality, second[i].intersection_cardinality);
        EXPECT_EQ(first[i].candidate_target_ids, second[i].candidate_target_ids);
        EXPECT_EQ(first[i].candidate_interval_ids, second[i].candidate_interval_ids);
    }
}

TEST(EngineTest, DuplicateStrainBatchIsRejected) {
    ScreeningEngine engine({target_set()});
    EXPECT_THROW(engine.screen_batch({strain("A", {}), strain("A", {})}),
                 std::invalid_argument);
}

TEST(LoaderTest, LoadsExplicitEmptyAndBoundaryStrains) {
    const auto dir = temp_dir("loader");
    write_file(dir / "strains.tsv",
               "strain_id\tmedium\tregistered_interval_count\n"
               "EMPTY\tMEA\t0\n"
               "SINGLE\tMEA\t1\n"
               "DUP\tMEA\t2\n");
    write_file(dir / "intervals.tsv",
               "strain_id\tinterval_id\tstart\tend\tstrand\n"
               "SINGLE\tG1\t100\t200\t+\n"
               "DUP\tG2\t100\t200\t+\n"
               "DUP\tG3\t100\t200\t+\n");
    write_file(dir / "targets.tsv",
               "target_id\tmedium\tcondition_version\ttarget_version\tstart\tend\tstrand\n"
               "T1\tMEA\tC1\tV1\t150\t160\t+\n");
    const auto corpus = strain_screen::load_corpus(
        (dir / "strains.tsv").string(), (dir / "intervals.tsv").string(),
        (dir / "targets.tsv").string());
    ASSERT_EQ(corpus.strains.size(), 3U);
    EXPECT_EQ(corpus.strains[0].intervals.size(), 0U);
    EXPECT_EQ(corpus.strains[1].intervals.size(), 1U);
    EXPECT_EQ(corpus.strains[2].intervals.size(), 2U);
    std::filesystem::remove_all(dir);
}

TEST(LoaderTest, DeclaredCountMismatchFailsLoudly) {
    const auto dir = temp_dir("mismatch");
    write_file(dir / "strains.tsv",
               "strain_id\tmedium\tregistered_interval_count\n"
               "S\tMEA\t2\n");
    write_file(dir / "intervals.tsv",
               "strain_id\tinterval_id\tstart\tend\tstrand\n"
               "S\tG1\t1\t2\t+\n");
    write_file(dir / "targets.tsv",
               "target_id\tmedium\tcondition_version\ttarget_version\tstart\tend\tstrand\n"
               "T\tMEA\tC\tV\t1\t2\t+\n");
    EXPECT_THROW(strain_screen::load_corpus((dir / "strains.tsv").string(),
                                            (dir / "intervals.tsv").string(),
                                            (dir / "targets.tsv").string()),
                 std::runtime_error);
    std::filesystem::remove_all(dir);
}

}  // namespace
