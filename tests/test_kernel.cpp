#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "gsb/io.h"
#include "gsb/kernel.h"

namespace {

gsb::RecordMeta meta(std::uint16_t channel, std::uint32_t bytes) {
    gsb::RecordMeta value;
    value.channel = channel;
    value.payload_bytes = bytes;
    return value;
}

gsb::Notice notice(std::uint64_t announce, std::uint16_t channel, std::uint64_t order,
                   std::optional<std::uint32_t> truncate) {
    gsb::Notice value;
    value.announce_seq = announce;
    value.channel = channel;
    value.target_order = order;
    value.truncate_pos = truncate;
    value.source_index = announce;
    return value;
}

}  // namespace

TEST(BatchParser, AcceptsBoundaryPayloadsAndRepeatedRows) {
    gsb::ParsedBatchLine parsed;
    std::string error;
    ASSERT_TRUE(gsb::parse_batch_line("3 900 7 -", parsed, error)) << error;
    EXPECT_EQ(parsed.channel, 3);
    EXPECT_EQ(parsed.tag, 900);
    EXPECT_EQ(parsed.payload_bytes, 0);

    ASSERT_TRUE(gsb::parse_batch_line("3 901 7 1 af", parsed, error)) << error;
    EXPECT_EQ(parsed.payload_bytes, 1);

    ASSERT_TRUE(gsb::parse_batch_line("3 902 7 4 deadbeef", parsed, error)) << error;
    EXPECT_EQ(parsed.payload_bytes, 4);

    ASSERT_TRUE(gsb::parse_batch_line("3 903 7 4 deadbeef", parsed, error)) << error;
    EXPECT_EQ(parsed.payload_bytes, 4);
}

TEST(BatchParser, RejectsMismatchedDeclaredLength) {
    gsb::ParsedBatchLine parsed;
    std::string error;
    EXPECT_FALSE(gsb::parse_batch_line("3 900 7 5 deadbeef", parsed, error));
    EXPECT_FALSE(error.empty());
}

TEST(NoticeParser, AcceptsThreeColumnAndKeyValueForms) {
    gsb::ParsedNoticeLine parsed;
    std::string error;
    ASSERT_TRUE(gsb::parse_notice_line("3 42 0", 0, parsed, error)) << error;
    EXPECT_EQ(parsed.notice.channel, 3);
    ASSERT_TRUE(parsed.notice.target_order.has_value());
    EXPECT_EQ(*parsed.notice.target_order, 42u);
    ASSERT_TRUE(parsed.notice.truncate_pos.has_value());
    EXPECT_EQ(*parsed.notice.truncate_pos, 0u);

    ASSERT_TRUE(gsb::parse_notice_line(
        "channel=4 target_tag=700 truncate=4 announce_seq=9", 1, parsed, error))
        << error;
    EXPECT_EQ(parsed.notice.channel, 4);
    EXPECT_EQ(parsed.notice.announce_seq, 9u);
    ASSERT_TRUE(parsed.notice.target_tag.has_value());
    EXPECT_EQ(*parsed.notice.target_tag, 700u);
}

TEST(AbortPlan, TruncationOnlyAffectsOwningChannel) {
    std::array<gsb::RecordMeta, 6> records{{
        meta(0, 8), meta(1, 8), meta(0, 8), meta(1, 8), meta(0, 8), meta(1, 8),
    }};
    gsb::AbortPlan plan(2, {true, true});
    plan.add(notice(1, 0, 3, 3));
    auto probe = [&](std::uint64_t order, gsb::RecordMeta& out) {
        if (order == 0 || order > records.size()) {
            return false;
        }
        out = records[order - 1];
        return true;
    };
    auto resolutions = plan.resolve(probe, {});
    ASSERT_EQ(resolutions.size(), 1u);
    EXPECT_EQ(resolutions[0].code, gsb::NoticeCode::Applied);

    EXPECT_EQ(plan.status_at(0, 1), gsb::FinalStatus::Completed);
    EXPECT_EQ(plan.status_at(0, 1), gsb::FinalStatus::Completed);
    std::uint32_t truncate = 0;
    EXPECT_EQ(plan.status_at(0, 3, &truncate), gsb::FinalStatus::Aborted);
    EXPECT_EQ(truncate, 3u);
    EXPECT_EQ(plan.status_at(0, 5), gsb::FinalStatus::NotStarted);
    for (std::uint64_t order : {1u, 2u, 4u, 6u}) {
        EXPECT_EQ(plan.status_at(1, order), gsb::FinalStatus::Completed);
    }
}

TEST(AbortPlan, InvalidNoticesHaveExplicitClassifications) {
    std::array<gsb::RecordMeta, 3> records{{meta(0, 4), meta(1, 8), meta(0, 2)}};
    gsb::AbortPlan plan(3, {true, true, false});
    plan.add(notice(1, 9, 1, 1));   // unknown channel
    plan.add(notice(2, 1, 1, 1));   // target belongs to channel 0
    plan.add(notice(3, 0, 2, 1));   // target belongs to channel 1
    plan.add(notice(4, 0, 1, 5));   // beyond four-byte instruction
    plan.add(notice(5, 0, 1, std::nullopt));
    auto probe = [&](std::uint64_t order, gsb::RecordMeta& out) {
        if (order == 0 || order > records.size()) {
            return false;
        }
        out = records[order - 1];
        return true;
    };
    auto resolutions = plan.resolve(probe, {});
    ASSERT_EQ(resolutions.size(), 5u);
    EXPECT_EQ(resolutions[0].code, gsb::NoticeCode::UnknownChannel);
    EXPECT_EQ(resolutions[1].code, gsb::NoticeCode::TargetOrderOnOtherChannel);
    EXPECT_EQ(resolutions[2].code, gsb::NoticeCode::TargetOrderOnOtherChannel);
    EXPECT_EQ(resolutions[3].code, gsb::NoticeCode::TruncatePositionOutOfRange);
    EXPECT_EQ(resolutions[4].code, gsb::NoticeCode::TruncatePositionMissing);
    EXPECT_FALSE(plan.cut(0).active);
}

TEST(AbortPlan, FirstValidNoticeWinsAndLaterNoticeIsSuperseded) {
    std::array<gsb::RecordMeta, 4> records{{meta(0, 8), meta(0, 8), meta(0, 8), meta(0, 8)}};
    gsb::AbortPlan plan(1, {true});
    plan.add(notice(1, 0, 2, 99));
    plan.add(notice(2, 0, 3, 2));
    plan.add(notice(3, 0, 3, 1));
    auto probe = [&](std::uint64_t order, gsb::RecordMeta& out) {
        if (order == 0 || order > records.size()) {
            return false;
        }
        out = records[order - 1];
        return true;
    };
    auto resolutions = plan.resolve(probe, {});
    EXPECT_EQ(resolutions[0].code, gsb::NoticeCode::TruncatePositionOutOfRange);
    EXPECT_EQ(resolutions[1].code, gsb::NoticeCode::Applied);
    EXPECT_EQ(resolutions[2].code, gsb::NoticeCode::Superseded);
    ASSERT_TRUE(plan.cut(0).active);
    EXPECT_EQ(plan.cut(0).target_order, 3u);
    EXPECT_EQ(plan.cut(0).truncate_pos, 2u);
}

TEST(AbortPlan, TargetTagCanResolveToOrder) {
    gsb::AbortPlan plan(1, {true});
    gsb::Notice tagged;
    tagged.announce_seq = 1;
    tagged.channel = 0;
    tagged.target_tag = 700;
    tagged.truncate_pos = 0;
    plan.add(tagged);
    auto probe = [](std::uint64_t order, gsb::RecordMeta& out) {
        if (order != 2) {
            return false;
        }
        out = meta(0, 4);
        return true;
    };
    auto lookup = [](std::uint64_t tag, std::uint64_t& order) {
        if (tag != 700) {
            return false;
        }
        order = 2;
        return true;
    };
    auto resolutions = plan.resolve(probe, lookup);
    ASSERT_EQ(resolutions.size(), 1u);
    EXPECT_EQ(resolutions[0].code, gsb::NoticeCode::Applied);
    EXPECT_EQ(resolutions[0].target_order, 2u);
}

TEST(AbortPlan, EmptyInstructionCanBeAbortedAtByteZero) {
    gsb::AbortPlan plan(1, {true});
    plan.add(notice(1, 0, 1, 0));
    auto probe = [](std::uint64_t order, gsb::RecordMeta& out) {
        if (order != 1) {
            return false;
        }
        out = meta(0, 0);
        return true;
    };
    auto resolutions = plan.resolve(probe, {});
    EXPECT_EQ(resolutions[0].code, gsb::NoticeCode::Applied);
    std::uint32_t truncate = 99;
    EXPECT_EQ(plan.status_at(0, 1, &truncate), gsb::FinalStatus::Aborted);
    EXPECT_EQ(truncate, 0u);
}
