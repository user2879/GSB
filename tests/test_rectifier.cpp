#include "astro/rectifier.hpp"

#include <gtest/gtest.h>

using namespace astro;

namespace {

Notice candidate(const std::string& id, std::uint64_t revision,
                 const std::string& category = "超新星",
                 std::string name = "候选目标") {
    Notice notice;
    notice.doc_id = "doc-" + id + "-" + std::to_string(revision);
    notice.kind = "CAND";
    notice.target_id = id;
    notice.revision = revision;
    notice.category = category;
    notice.issued_at = "2026-12-12T01:00:00Z";
    notice.start_offset = 0;
    notice.end_offset = 100;
    FieldValue field;
    field.key = "target_name";
    field.text = name;
    field.line_offset = 40;
    field.value_offset = 52;
    notice.fields.push_back(field);
    FieldValue magnitude;
    magnitude.key = "magnitude";
    magnitude.text = "18.4";
    magnitude.line_offset = 70;
    magnitude.value_offset = 80;
    notice.fields.push_back(magnitude);
    return notice;
}

Notice revocation(const std::string& id, std::uint64_t revision,
                 const std::string reason = "DATA_QUALITY") {
    Notice notice;
    notice.doc_id = "rev-" + id + "-" + std::to_string(revision);
    notice.kind = "CANC";
    notice.target_id = id;
    notice.revision = revision;
    notice.category = reason;
    notice.start_offset = 200;
    notice.end_offset = 280;
    return notice;
}

Notice reconfirm(const std::string& id, std::uint64_t revision,
                 const std::string& category = "超新星") {
    Notice notice = candidate(id, revision, category, "再确认目标");
    notice.doc_id = "conf-" + id + "-" + std::to_string(revision);
    notice.kind = "CONF";
    return notice;
}

}  // namespace

TEST(RectifierTest, UnknownLookupIsExplicit) {
    Rectifier rectifier({"超新星"});
    TargetView missing = rectifier.lookup("NEVER-SEEN");
    EXPECT_FALSE(missing.known);
    EXPECT_EQ(missing.status, TargetStatus::Unknown);
    EXPECT_FALSE(missing.dispatchable);
}

TEST(RectifierTest, CandidateCountsKnownAndUnknownCategories) {
    Rectifier rectifier({"超新星", "伽马暴"});
    rectifier.apply(candidate("T1", 1, "超新星"), 0);
    rectifier.apply(candidate("T2", 1, "奇怪候选"), 0);

    Summary summary = rectifier.summary();
    EXPECT_EQ(summary.dispatchable, 2U);
    EXPECT_EQ(summary.categories.at("超新星"), 1U);
    EXPECT_EQ(summary.categories.at("其他"), 1U);
    EXPECT_EQ(summary.unknown_category, 1U);

    TargetView second = rectifier.lookup("T2");
    EXPECT_EQ(second.summary_category, "其他");
    EXPECT_EQ(second.declared_category, "奇怪候选");
    EXPECT_TRUE(second.dispatchable);
}

TEST(RectifierTest, RevocationImmediatelyRemovesAndKeepsLastRevision) {
    Rectifier rectifier({"超新星"});
    rectifier.apply(candidate("T1", 3, "超新星", "高版本目标"), 1000);
    const LatencySample* sample =
        rectifier.apply(revocation("T1", 4, "DUPLICATE"), 0);

    ASSERT_NE(sample, nullptr);
    EXPECT_EQ(sample->target_id, "T1");
    EXPECT_EQ(sample->reason, "DUPLICATE");
    EXPECT_GE(sample->latency_ns, 0);

    TargetView view = rectifier.lookup("T1");
    EXPECT_EQ(view.status, TargetStatus::Revoked);
    EXPECT_FALSE(view.valid);
    EXPECT_FALSE(view.dispatchable);
    EXPECT_EQ(view.revoke_reason, "DUPLICATE");
    EXPECT_EQ(view.last_effective_revision, 3U);
    EXPECT_EQ(view.fields.at(0).text, "高版本目标");

    Summary summary = rectifier.summary();
    EXPECT_EQ(summary.dispatchable, 0U);
    EXPECT_EQ(summary.revoked, 1U);
    EXPECT_EQ(summary.categories.count("超新星"), 0U);
    EXPECT_EQ(rectifier.latencyReport().count, 1U);
}

TEST(RectifierTest, DuplicateRevocationConvergesAndDoesNotExitTwice) {
    Rectifier rectifier({"超新星"});
    rectifier.apply(candidate("T1", 1), 0);
    ASSERT_NE(rectifier.apply(revocation("T1", 2), 0), nullptr);
    EXPECT_EQ(rectifier.apply(revocation("T1", 3, "SCHEDULE"), 0), nullptr);
    EXPECT_EQ(rectifier.apply(revocation("T1", 4, ""), 0), nullptr);

    TargetView view = rectifier.lookup("T1");
    EXPECT_EQ(view.status, TargetStatus::Revoked);
    EXPECT_EQ(view.revoke_reason, "SCHEDULE");
    EXPECT_EQ(rectifier.latencyReport().count, 1U);
    EXPECT_EQ(rectifier.findings().size(), 2U);
}

TEST(RectifierTest, NewerReconfirmationRestoresTargetAndSummary) {
    Rectifier rectifier({"超新星"});
    rectifier.apply(candidate("T1", 1), 0);
    rectifier.apply(revocation("T1", 2), 0);
    rectifier.apply(reconfirm("T1", 3), 0);

    TargetView view = rectifier.lookup("T1");
    EXPECT_EQ(view.status, TargetStatus::Active);
    EXPECT_TRUE(view.valid);
    EXPECT_TRUE(view.dispatchable);
    EXPECT_TRUE(view.revoke_reason.empty());
    EXPECT_EQ(view.revision, 3U);
    EXPECT_EQ(rectifier.summary().categories.at("超新星"), 1U);
}

TEST(RectifierTest, LowRevisionLateDoesNotOverwriteHighRevision) {
    Rectifier rectifier({"超新星"});
    Notice high = candidate("T1", 7, "超新星", "高序号原文");
    rectifier.apply(high, 0);
    Notice low = candidate("T1", 2, "超新星", "迟到低序号");
    rectifier.apply(low, 0);

    TargetView view = rectifier.lookup("T1");
    EXPECT_EQ(view.revision, 7U);
    EXPECT_EQ(view.fields.at(0).text, "高序号原文");
    bool ignored = false;
    for (const Finding& finding : rectifier.findings()) {
        if (finding.category == "LATE_REVISION_IGNORED") ignored = true;
    }
    EXPECT_TRUE(ignored);
}

TEST(RectifierTest, EarlyRevocationIsPendingUntilNewerReconfirm) {
    Rectifier rectifier({"超新星"});
    rectifier.apply(revocation("EARLY", 1, "EARLY_NOTICE"), 0);
    TargetView pending = rectifier.lookup("EARLY");
    EXPECT_EQ(pending.status, TargetStatus::PendingCorrection);
    EXPECT_FALSE(pending.dispatchable);
    EXPECT_FALSE(pending.valid);

    rectifier.apply(candidate("EARLY", 2, "超新星", "迟到原结果"), 0);
    TargetView still_pending = rectifier.lookup("EARLY");
    EXPECT_EQ(still_pending.status, TargetStatus::PendingCorrection);
    EXPECT_FALSE(still_pending.dispatchable);
    EXPECT_EQ(still_pending.fields.at(0).text, "迟到原结果");

    rectifier.apply(reconfirm("EARLY", 3), 0);
    TargetView active = rectifier.lookup("EARLY");
    EXPECT_EQ(active.status, TargetStatus::Active);
    EXPECT_TRUE(active.dispatchable);
    EXPECT_EQ(rectifier.summary().dispatchable, 1U);
}

TEST(RectifierTest, StaleReconfirmCannotClearEarlyRevocation) {
    Rectifier rectifier({"超新星"});
    rectifier.apply(revocation("EARLY", 10), 0);
    rectifier.apply(candidate("EARLY", 1), 0);
    rectifier.apply(reconfirm("EARLY", 2), 0);
    TargetView view = rectifier.lookup("EARLY");
    EXPECT_EQ(view.status, TargetStatus::PendingCorrection);
    EXPECT_FALSE(view.dispatchable);
}

TEST(RectifierTest, TruncatedTargetIsLedgered) {
    Rectifier rectifier;
    FieldValue partial;
    partial.key = "target_name";
    partial.text = "半截";
    rectifier.recordTruncated("BROKEN", 1234, 1300, {partial});
    TargetView view = rectifier.lookup("BROKEN");
    EXPECT_EQ(view.status, TargetStatus::Truncated);
    EXPECT_EQ(view.quality, QualityClass::TruncatedTarget);
    EXPECT_FALSE(view.dispatchable);
    EXPECT_EQ(view.first_offset, 1234U);
    EXPECT_EQ(rectifier.summary().truncated, 1U);
}
