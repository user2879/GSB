#include "astro/rectifier.hpp"
#include "astro/stream_parser.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

using namespace astro;

namespace {

std::string block(const std::string& doc, const std::string& kind,
                 const std::string& target, std::uint64_t revision,
                 const std::string& category,
                 const std::vector<std::pair<std::string, std::string>>& fields) {
    std::string text = "ASTRO|1|" + doc + '|' + kind + '|' + target + '|' +
                       std::to_string(revision) + '|' + category +
                       "|2026-12-12T01:00:00Z\n";
    for (const auto& [key, value] : fields) {
        text += key + '=' + value + '\n';
    }
    text += "END|" + doc + '\n';
    return text;
}

void feedInChunks(StreamParser& parser, const std::string& bytes,
                  std::size_t chunk_size) {
    for (std::size_t offset = 0; offset < bytes.size(); offset += chunk_size) {
        std::size_t size = std::min(chunk_size, bytes.size() - offset);
        parser.feed(bytes.data() + offset, size);
    }
}

}  // namespace

TEST(MidstreamQueryTest, EarlyRevocationIsVisibleNonDispatchableAtEveryStage) {
    Rectifier rectifier({"超新星"});
    StreamParser parser(rectifier);

    const std::string early_cancel =
        block("E1", "CANC", "EARLY", 1, "EARLY_NOTICE", {});
    parser.feed(early_cancel.data(), early_cancel.size());
    TargetView pending = rectifier.lookup("EARLY");
    EXPECT_EQ(pending.status, TargetStatus::PendingCorrection);
    EXPECT_FALSE(pending.valid);
    EXPECT_FALSE(pending.dispatchable);
    EXPECT_EQ(pending.revoke_reason, "EARLY_NOTICE");

    const std::string original = block(
        "E2", "CAND", "EARLY", 2, "超新星",
        {{"target_name", "迟到原结果"}, {"coords", "01h02m +03d04"}});
    feedInChunks(parser, original, 3);
    TargetView attached = rectifier.lookup("EARLY");
    EXPECT_EQ(attached.status, TargetStatus::PendingCorrection);
    EXPECT_FALSE(attached.dispatchable);
    EXPECT_EQ(attached.fields.at(0).text, "迟到原结果");

    const std::string reconfirm = block(
        "E3", "CONF", "EARLY", 3, "超新星",
        {{"target_name", "补正确认"}, {"coords", "01h03m +03d05"},
         {"magnitude", "15.9"}});
    feedInChunks(parser, reconfirm, 7);
    TargetView active = rectifier.lookup("EARLY");
    EXPECT_EQ(active.status, TargetStatus::Active);
    EXPECT_TRUE(active.valid);
    EXPECT_TRUE(active.dispatchable);
    EXPECT_EQ(active.revision, 3U);
    EXPECT_TRUE(active.revoke_reason.empty());

    TargetView ghost = rectifier.lookup("GHOST-NEVER-SEEN");
    EXPECT_FALSE(ghost.known);
    EXPECT_EQ(ghost.status, TargetStatus::Unknown);
    EXPECT_FALSE(ghost.dispatchable);

    parser.finish();
}

TEST(MidstreamQueryTest, RevocationExitsDispatchableSetBeforeFinish) {
    Rectifier rectifier({"超新星"});
    StreamParser parser(rectifier);

    const std::string candidate = block(
        "C1", "CAND", "T1", 1, "超新星",
        {{"target_name", "过程查询目标"}, {"coords", "10h00m +20d00"},
         {"magnitude", "18.4"}});
    parser.feed(candidate.data(), candidate.size());
    EXPECT_TRUE(rectifier.lookup("T1").dispatchable);

    const std::string revocation =
        block("C2", "CANC", "T1", 2, "DATA_QUALITY", {});
    const std::size_t cut = revocation.size() / 2;
    parser.feed(revocation.data(), cut);
    EXPECT_TRUE(rectifier.lookup("T1").dispatchable);
    EXPECT_EQ(rectifier.latencies().size(), 0U);

    parser.feed(revocation.data() + cut, revocation.size() - cut);
    TargetView revoked = rectifier.lookup("T1");
    EXPECT_EQ(revoked.status, TargetStatus::Revoked);
    EXPECT_FALSE(revoked.valid);
    EXPECT_FALSE(revoked.dispatchable);
    EXPECT_EQ(revoked.last_effective_revision, 1U);
    EXPECT_EQ(revoked.revoke_reason, "DATA_QUALITY");
    ASSERT_EQ(rectifier.latencies().size(), 1U);
    EXPECT_EQ(rectifier.latencies().front().target_id, "T1");

    parser.finish();
    EXPECT_EQ(rectifier.summary().dispatchable, 0U);
}

TEST(MidstreamQueryTest, QueryDuringProcessReturnsCurrentRevisionAndReason) {
    Rectifier rectifier({"超新星", "伽马暴"});
    StreamParser parser(rectifier);

    feedInChunks(parser,
                 block("Q1", "CAND", "Q1", 4, "伽马暴",
                       {{"target_name", "当前版本"}, {"coords", "x"}}),
                 5);
    TargetView current = rectifier.lookup("Q1");
    EXPECT_EQ(current.revision, 4U);
    EXPECT_EQ(current.declared_category, "伽马暴");

    feedInChunks(parser, block("Q2", "CANC", "Q1", 5, "SCHEDULE_CONFLICT", {}), 11);
    TargetView revoked = rectifier.lookup("Q1");
    EXPECT_EQ(revoked.status, TargetStatus::Revoked);
    EXPECT_EQ(revoked.revoke_reason, "SCHEDULE_CONFLICT");
    EXPECT_EQ(revoked.last_effective_revision, 4U);
    EXPECT_EQ(revoked.fields.at(0).text, "当前版本");

    parser.finish();
}
