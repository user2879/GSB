#include "gage_rr/gage_rr.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <sstream>
#include <string>
#include <vector>

namespace {

using gage_rr::AnalysisOptions;
using gage_rr::GroupStatus;
using gage_rr::Record;
using gage_rr::StudyResult;

Record make_record(const std::string& study,
                   const std::string& op,
                   const std::string& part,
                   int repeat,
                   double value,
                   std::size_t arrival) {
    Record record;
    record.study_id = study;
    record.operator_id = op;
    record.part_id = part;
    record.repeat_id = std::to_string(repeat);
    record.value = value;
    record.arrival_index = arrival;
    return record;
}

const gage_rr::GroupResult& find_group(const StudyResult& study,
                                       const std::string& id) {
    for (const auto& group : study.groups) {
        if (group.group_id == id) {
            return group;
        }
    }
    throw std::runtime_error("group not found: " + id);
}

std::vector<Record> make_balanced_study() {
    std::vector<Record> records;
    const char* operators[] = {"A", "B"};
    const char* parts[] = {"P1", "P2"};
    const double part_base[] = {10.0, 20.0};
    const double op_offset[] = {0.0, 0.5};
    std::size_t arrival = 0;
    for (const char* op : operators) {
        for (int p = 0; p < 2; ++p) {
            const double values[] = {0.0, 0.1, -0.1};
            for (int r = 0; r < 3; ++r) {
                records.push_back(make_record("S1", op, parts[p], r + 1,
                                              part_base[p] + op_offset[op[0] - 'A'] +
                                                  values[r],
                                              arrival++));
            }
        }
    }
    return records;
}

}  // namespace

TEST(ParserTest, ParsesCsvWithHeaderAndComments) {
    std::string text =
        "# archive extract\n"
        "study_id,operator_id,part_id,repeat_id,value\n"
        "S1,A,P1,1,10.0\n"
        "S1,A,P1,2,10.2\n";
    gage_rr::ParseResult parsed;
    std::string error;
    ASSERT_TRUE(gage_rr::parse_records_text(text, parsed, error)) << error;
    ASSERT_EQ(parsed.records.size(), 2U);
    EXPECT_EQ(parsed.records[0].study_id, "S1");
    EXPECT_EQ(parsed.records[0].operator_id, "A");
    EXPECT_DOUBLE_EQ(parsed.records[1].value, 10.2);
}

TEST(ParserTest, ParsesWhitespaceWithoutHeader) {
    std::string text = "S1 A P1 1 10\nS1 A P1 2 10.5\n";
    gage_rr::ParseResult parsed;
    std::string error;
    ASSERT_TRUE(gage_rr::parse_records_text(text, parsed, error)) << error;
    ASSERT_EQ(parsed.records.size(), 2U);
    EXPECT_EQ(parsed.records[0].repeat_id, "1");
}

TEST(ParserTest, ParsesChineseHeaderAliases) {
    std::string text =
        "研究编号,操作者标识,工件编号,重复序号,测量值\n"
        "S1,A,P1,1,10\n";
    gage_rr::ParseResult parsed;
    std::string error;
    ASSERT_TRUE(gage_rr::parse_records_text(text, parsed, error)) << error;
    ASSERT_EQ(parsed.records.size(), 1U);
    EXPECT_EQ(parsed.records[0].operator_id, "A");
}

TEST(AnalysisTest, NormalGroupsHaveStableWithinAndBetweenVariation) {
    const auto records = make_balanced_study();
    const auto result = gage_rr::analyze(records);
    ASSERT_EQ(result.studies.size(), 1U);
    const StudyResult& study = result.studies[0];
    EXPECT_EQ(study.normal_group_count, 4U);
    ASSERT_TRUE(study.repeatability.has_value());
    EXPECT_NEAR(*study.repeatability, 0.1, 1e-9);
    ASSERT_TRUE(study.total_variation.has_value());
    EXPECT_GT(*study.total_variation, *study.repeatability);
    for (const auto& group : study.groups) {
        EXPECT_EQ(group.status, GroupStatus::Normal);
        EXPECT_TRUE(group.release_allowed);
        ASSERT_TRUE(group.repeatability.has_value());
        EXPECT_NEAR(*group.repeatability, 0.1, 1e-9);
        ASSERT_TRUE(group.reproducibility.has_value());
        ASSERT_TRUE(group.total_variation.has_value());
    }
}

TEST(AnalysisTest, SingletonAndConstantGroupsAreNeverReleased) {
    std::vector<Record> records = {
        make_record("S2", "A", "P1", 1, 5.0, 0),
        make_record("S2", "B", "P1", 1, 5.0, 1),
        make_record("S2", "A", "P2", 1, 6.0, 2),
        make_record("S2", "A", "P2", 2, 6.0, 3),
        make_record("S2", "A", "P2", 3, 6.0, 4),
        make_record("S2", "B", "P2", 1, 6.0, 5),
        make_record("S2", "B", "P2", 2, 6.0, 6),
        make_record("S2", "B", "P2", 3, 6.0, 7),
    };
    const auto result = gage_rr::analyze(records);
    const StudyResult& study = result.studies[0];
    EXPECT_TRUE(study.all_groups_indeterminate);
    EXPECT_FALSE(study.overall_conclusion_available);
    EXPECT_FALSE(study.total_variation.has_value());
    EXPECT_NE(std::find(study.business_codes.begin(), study.business_codes.end(),
                        "E_INDETERMINATE"),
              study.business_codes.end());
    for (const auto& group : study.groups) {
        EXPECT_FALSE(group.release_allowed);
        EXPECT_FALSE(group.repeatability.has_value());
        EXPECT_FALSE(group.total_variation.has_value());
        EXPECT_TRUE(group.status == GroupStatus::IndeterminateSingleRepeat ||
                    group.status == GroupStatus::LowConfidenceConstant);
    }
    for (const auto& aggregate : result.release_summary) {
        EXPECT_FALSE(aggregate.release_allowed);
    }
}

TEST(AnalysisTest, OutlierIsFlaggedWithoutDroppingTheGroup) {
    std::vector<Record> records = make_balanced_study();
    // B/P2/repeat 3 becomes a far-high reading.
    for (Record& record : records) {
        if (record.operator_id == "B" && record.part_id == "P2" &&
            record.repeat_id == "3") {
            record.value = 100.0;
        }
    }
    const auto result = gage_rr::analyze(records);
    const StudyResult& study = result.studies[0];
    const auto& outlier = find_group(study, "B::P2");
    EXPECT_EQ(outlier.status, GroupStatus::RetestOutlier);
    EXPECT_FALSE(outlier.release_allowed);
    EXPECT_EQ(outlier.outlier_repeat_count, 1U);
    ASSERT_EQ(outlier.outlier_repeat_ids.size(), 1U);
    EXPECT_EQ(outlier.outlier_repeat_ids[0], "3");
    EXPECT_NE(std::find(outlier.reason_categories.begin(),
                        outlier.reason_categories.end(), "OUTLIER_REPEAT"),
              outlier.reason_categories.end());
    EXPECT_FALSE(study.retest_group_ids.empty());
    EXPECT_TRUE(study.total_variation.has_value());
    EXPECT_LT(*study.total_variation, 20.0);
    for (const auto& group : study.groups) {
        if (group.group_id != "B::P2") {
            EXPECT_EQ(group.status, GroupStatus::Normal);
            EXPECT_TRUE(group.release_allowed);
        }
    }
}

TEST(AnalysisTest, TwoRepeatFarHighReadingIsStillActionable) {
    std::vector<Record> records = {
        make_record("S6", "A", "P1", 1, 10.0, 0),
        make_record("S6", "A", "P1", 2, 100.0, 1),
        make_record("S6", "B", "P1", 1, 10.0, 2),
        make_record("S6", "B", "P1", 2, 10.1, 3),
    };
    const auto result = gage_rr::analyze(records);
    const auto& group = find_group(result.studies[0], "A::P1");
    EXPECT_EQ(group.status, GroupStatus::RetestOutlier);
    EXPECT_EQ(group.outlier_repeat_count, 1U);
    EXPECT_FALSE(group.release_allowed);
}

TEST(AnalysisTest, MissingOperatorPartCellIsSynthesizedAndHeld) {
    std::vector<Record> records;
    std::size_t arrival = 0;
    const char* ops[] = {"A", "B"};
    const char* parts[] = {"P1", "P2", "P3"};
    const double bases[] = {10.0, 20.0, 30.0};
    for (int o = 0; o < 2; ++o) {
        for (int p = 0; p < 3; ++p) {
            if (o == 1 && p == 1) {
                continue;  // The whole B x P2 cell is absent.
            }
            const double noise[] = {0.0, 0.1, -0.1};
            for (int r = 0; r < 3; ++r) {
                records.push_back(make_record("S4", ops[o], parts[p], r + 1,
                                              bases[p] + 0.2 * o + noise[r],
                                              arrival++));
            }
        }
    }
    const auto result = gage_rr::analyze(records);
    const StudyResult& study = result.studies[0];
    ASSERT_EQ(study.expected_group_count, 6U);
    EXPECT_EQ(study.missing_group_count, 1U);
    const auto& missing = find_group(study, "B::P2");
    EXPECT_EQ(missing.status, GroupStatus::Missing);
    EXPECT_FALSE(missing.release_allowed);
    EXPECT_EQ(missing.reason_categories.front(), "OPERATOR_PART_MISSING");
    EXPECT_TRUE(study.total_variation.has_value());
}

TEST(AnalysisTest, CrossStudyAggregationBlocksAnyNonNormalOccurrence) {
    std::vector<Record> records = make_balanced_study();
    std::size_t arrival = records.size();
    records.push_back(make_record("S5", "A", "P1", 1, 1.0, arrival++));
    records.push_back(make_record("S5", "A", "P1", 2, 1.0, arrival++));
    const auto result = gage_rr::analyze(records);
    bool found = false;
    for (const auto& aggregate : result.release_summary) {
        if (aggregate.operator_id == "A" && aggregate.part_id == "P1") {
            found = true;
            EXPECT_FALSE(aggregate.release_allowed);
            EXPECT_GE(aggregate.low_confidence_occurrences, 1U);
        }
    }
    EXPECT_TRUE(found);
}

TEST(AnalysisTest, PrefixReplayDoesNotPublishOpenPartConclusions) {
    const auto full_records = make_balanced_study();
    const auto full = gage_rr::analyze(full_records);
    const auto& final_group = find_group(full.studies[0], "A::P1");

    // Include both operators for P1, while B/P2 has not arrived.  Without full
    // file hints every group is provisional; with hints P1 alone is closable.
    std::vector<Record> prefix(full_records.begin(), full_records.begin() + 9);
    AnalysisOptions options;
    options.finalize = false;
    options.prefix_mode = true;
    const auto partial = gage_rr::analyze(prefix, options);
    const StudyResult& study = partial.studies[0];
    const auto& closed = find_group(study, "A::P1");
    const auto& open = find_group(study, "A::P2");
    EXPECT_EQ(closed.stability, gage_rr::Stability::Provisional);
    EXPECT_FALSE(closed.repeatability.has_value());
    EXPECT_EQ(open.stability, gage_rr::Stability::Provisional);
    EXPECT_FALSE(open.repeatability.has_value());
    EXPECT_TRUE(open.provisional_repeatability.has_value());
    EXPECT_FALSE(study.overall_conclusion_available);

    // A replay driver that retains the complete file can safely close P1 using
    // the full-file part boundary and operator set.
    gage_rr::AnalysisOptions::ReplayHints hints;
    for (const Record& record : full_records) {
        const std::string key = record.study_id + '\x1f' + record.part_id;
        hints.final_part_last_arrival[key] =
            std::max(hints.final_part_last_arrival[key], record.arrival_index);
        hints.final_part_operators[key].insert(record.operator_id);
    }
    options.replay_hints = &hints;
    const auto hinted = gage_rr::analyze(prefix, options);
    const auto& stable = find_group(hinted.studies[0], "A::P1");
    EXPECT_EQ(stable.stability, gage_rr::Stability::Final);
    ASSERT_TRUE(stable.repeatability.has_value());
    ASSERT_TRUE(final_group.repeatability.has_value());
    EXPECT_DOUBLE_EQ(*stable.repeatability, *final_group.repeatability);
}

TEST(AnalysisTest, OperatorMajorArrivalDoesNotCloseAPartEarly) {
    std::vector<Record> records;
    std::size_t arrival = 0;
    const char* operators[] = {"A", "B", "C"};
    const char* parts[] = {"P1", "P2"};
    for (const char* op : operators) {
        for (int p = 0; p < 2; ++p) {
            const double base = p == 0 ? 10.0 : 20.0;
            const double offset = (op[0] - 'A') * 0.3;
            for (int repeat = 1; repeat <= 3; ++repeat) {
                records.push_back(make_record(
                    "ORDER", op, parts[p], repeat,
                    base + offset + (repeat - 2) * 0.1, arrival++));
            }
        }
    }
    // A and B have finished; C has not arrived yet.  P1 must stay provisional.
    std::vector<Record> prefix(records.begin(), records.begin() + 12);
    AnalysisOptions options;
    options.finalize = false;
    options.prefix_mode = true;
    const auto partial = gage_rr::analyze(prefix, options);
    const auto& p1 = find_group(partial.studies[0], "A::P1");
    EXPECT_EQ(p1.stability, gage_rr::Stability::Provisional);
    EXPECT_FALSE(p1.repeatability.has_value());
    EXPECT_TRUE(p1.provisional_repeatability.has_value());
}

TEST(ReferenceTest, ComparesMatchedGroupAndStudyValues) {
    const auto records = make_balanced_study();
    const auto result = gage_rr::analyze(records);
    const StudyResult& study = result.studies[0];
    const auto& group = find_group(study, "A::P1");
    std::vector<gage_rr::ReferenceEntry> entries(1);
    entries[0].study_id = "S1";
    entries[0].operator_id = "A";
    entries[0].part_id = "P1";
    entries[0].repeatability = group.repeatability;
    entries[0].reproducibility = group.reproducibility;
    entries[0].total_variation = study.total_variation;
    const auto comparison = gage_rr::compare_with_reference(result, entries);
    ASSERT_EQ(comparison.group_repeatability.compared, 1U);
    EXPECT_NEAR(comparison.group_repeatability.median_relative_error, 0.0, 1e-12);
    EXPECT_TRUE(comparison.group_repeatability.pass_8_percent);
    EXPECT_TRUE(comparison.study_total_variation.pass_10_percent);
}

TEST(PerformanceTest, FiveHundredMeasurementsStayUnderSeventyMilliseconds) {
    std::vector<Record> records;
    records.reserve(500);
    std::size_t arrival = 0;
    int count = 0;
    for (int op = 0; op < 5; ++op) {
        for (int part = 0; part < 20 && count < 500; ++part) {
            for (int repeat = 1; repeat <= 5 && count < 500; ++repeat) {
                const double value = part * 2.0 + op * 0.3 +
                                     (repeat - 3) * 0.05;
                records.push_back(make_record("perf", "O" + std::to_string(op),
                                              "P" + std::to_string(part), repeat,
                                              value, arrival++));
                ++count;
            }
        }
    }
    const auto start = std::chrono::steady_clock::now();
    const auto result = gage_rr::analyze(records);
    const auto stop = std::chrono::steady_clock::now();
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(stop - start)
            .count();
    EXPECT_EQ(result.record_count, 500U);
    EXPECT_LT(elapsed, 70);
}
