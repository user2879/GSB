#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "stageflow/rectifier.hpp"
#include "test_support.hpp"

namespace {

test_support::PacketSpec packet(uint64_t id, uint16_t seq, uint16_t count,
                                std::string payload, uint64_t capture) {
  return test_support::PacketSpec{id, seq, count, capture, std::move(payload)};
}

}  // namespace

TEST(Rectifier, InterleavingAndDuplicatesStayInsideTheirStage) {
  const std::string one =
      "BEGIN name=\"一\" time=100\nFIELD name=\"a\" value=\"11\"\nEND time=190\n";
  const std::string two =
      "BEGIN name=\"二\" time=200\nFIELD name=\"b\" value=\"22\"\nEND time=290\n";
  std::vector<test_support::PacketSpec> packets{
      packet(1, 2, 2, one.substr(one.size() / 2), 102),
      packet(2, 1, 2, two.substr(0, two.size() / 2), 200),
      packet(1, 1, 2, one.substr(0, one.size() / 2), 101),
      packet(2, 2, 2, two.substr(two.size() / 2), 202),
      packet(1, 2, 2, one.substr(one.size() / 2), 102),
  };
  stageflow::Rectifier rectifier;
  test_support::feedChunked(&rectifier, test_support::concatPackets(packets), 3);

  ASSERT_EQ(rectifier.orderedRecords().size(), 2u);
  const auto* first = test_support::findRecord(rectifier, 1);
  const auto* second = test_support::findRecord(rectifier, 2);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  ASSERT_EQ(first->fields.size(), 1u);
  ASSERT_EQ(second->fields.size(), 1u);
  EXPECT_EQ(rectifier.materializeField(*first, first->fields[0]).value, "11");
  EXPECT_EQ(rectifier.materializeField(*second, second->fields[0]).value, "22");
  EXPECT_EQ(first->duplicate_segments, 1u);
  EXPECT_EQ(second->duplicate_segments, 0u);
  EXPECT_LE(first->time_end_ns, second->time_start_ns);
  EXPECT_EQ(rectifier.overlapCount(), 0u);
}

TEST(Rectifier, MissingAndUnclosedAreSeparateFindings) {
  std::vector<test_support::PacketSpec> packets{
      packet(10, 1, 3, "BEGIN name=\"缺\" time=100\n", 101),
      packet(10, 3, 3, "FIELD name=\"late\" value=\"3\"\n", 103),
      packet(11, 1, 2, "BEGIN name=\"闭\" time=200\n", 201),
      packet(11, 2, 2, "FIELD name=\"v\" value=\"2\"\n", 202),
  };
  stageflow::Rectifier rectifier;
  test_support::feedChunked(&rectifier, test_support::concatPackets(packets), 5);

  const auto* missing = test_support::findRecord(rectifier, 10);
  const auto* unclosed = test_support::findRecord(rectifier, 11);
  ASSERT_NE(missing, nullptr);
  ASSERT_NE(unclosed, nullptr);
  EXPECT_EQ(missing->status, stageflow::StageStatus::MissingSegments);
  EXPECT_EQ(missing->missing_segments,
            std::vector<uint16_t>({2}));
  EXPECT_FALSE(missing->has_end_marker);
  EXPECT_EQ(unclosed->status, stageflow::StageStatus::Unclosed);
  EXPECT_TRUE(unclosed->has_all_segments);
  EXPECT_FALSE(unclosed->has_end_marker);

  bool saw_missing = false;
  bool saw_unclosed = false;
  for (const auto& finding : rectifier.findings()) {
    saw_missing = saw_missing || finding.kind == "MISSING_SEGMENT";
    saw_unclosed = saw_unclosed || finding.kind == "UNCLOSED_STAGE";
  }
  EXPECT_TRUE(saw_missing);
  EXPECT_TRUE(saw_unclosed);
}

TEST(Rectifier, IllegalEscapeUsesTheWireBytePositionAfterReassembly) {
  const std::string payload =
      "BEGIN name=\"坏\" time=1\n"
      "FIELD name=\"v\" value=\"前\\q后\"\n"
      "END time=2\n";
  const size_t slash = payload.find("\\q");
  const size_t split = slash + 1;
  std::vector<test_support::PacketSpec> packets{
      packet(20, 1, 2, payload.substr(0, split), 1),
      packet(20, 2, 2, payload.substr(split), 2),
  };
  stageflow::Rectifier rectifier;
  test_support::feedChunked(&rectifier, test_support::concatPackets(packets), 1);

  const auto* record = test_support::findRecord(rectifier, 20);
  ASSERT_NE(record, nullptr);
  EXPECT_EQ(record->status, stageflow::StageStatus::InvalidEscape);
  EXPECT_TRUE(record->has_illegal_escape);
  ASSERT_EQ(record->invalid_escape_count, 1u);
  const auto found = std::find_if(
      rectifier.findings().begin(), rectifier.findings().end(),
      [](const stageflow::Finding& finding) {
        return finding.kind == "ILLEGAL_ESCAPE";
      });
  ASSERT_NE(found, rectifier.findings().end());
  EXPECT_EQ(found->offset, stageflow::kHeaderBytes + slash);
}

TEST(Rectifier, QueryBeforeCompletionNeverFallsBackToAnotherStage) {
  std::vector<test_support::PacketSpec> packets{
      packet(30, 1, 2, "BEGIN name=\"甲\" time=10\nFIELD name=\"a\" value=\"1\"\n", 11),
      packet(31, 1, 1, "BEGIN name=\"乙\" time=20\nFIELD name=\"b\" value=\"2\"\nEND time=29\n", 21),
      packet(30, 2, 2, "END time=19\n", 12),
  };
  stageflow::Rectifier rectifier;
  std::vector<uint8_t> first_packet = test_support::packetBytes(packets[0]);
  stageflow::Rectifier incremental;
  incremental.feed(first_packet.data(), first_packet.size());
  const auto incomplete = incremental.query(30);
  EXPECT_TRUE(incomplete.found);
  EXPECT_FALSE(incomplete.complete);
  EXPECT_EQ(incomplete.stage_name, "甲");
  EXPECT_EQ(incomplete.status, stageflow::StageStatus::MissingSegments);
  EXPECT_FALSE(incomplete.fields.empty());

  test_support::feedChunked(&incremental, test_support::concatPackets(packets), 4);
  const auto complete = incremental.query(30);
  EXPECT_TRUE(complete.found);
  EXPECT_TRUE(complete.complete);
  EXPECT_EQ(complete.stage_name, "甲");
  const auto missing = incremental.query(999);
  EXPECT_FALSE(missing.found);
}

TEST(Rectifier, SmallerPacketsPreserveTheSameBothRanges) {
  const std::string payload =
      "BEGIN name=\"位置\" time=500\n"
      "FIELD name=\"v\" value=\"值\\u4e00\"\n"
      "END time=590\n";
  std::vector<test_support::PacketSpec> packets;
  const size_t a = payload.size() / 3;
  const size_t b = 2 * payload.size() / 3;
  packets.push_back(packet(40, 1, 3, payload.substr(0, a), 501));
  packets.push_back(packet(40, 2, 3, payload.substr(a, b - a), 502));
  packets.push_back(packet(40, 3, 3, payload.substr(b), 503));
  const auto stream = test_support::concatPackets(packets);

  stageflow::Rectifier byte_rectifier;
  stageflow::Rectifier burst_rectifier;
  test_support::feedChunked(&byte_rectifier, stream, 1);
  test_support::feedChunked(&burst_rectifier, stream, 64);
  const auto* byte_record = test_support::findRecord(byte_rectifier, 40);
  const auto* burst_record = test_support::findRecord(burst_rectifier, 40);
  ASSERT_NE(byte_record, nullptr);
  ASSERT_NE(burst_record, nullptr);
  ASSERT_EQ(byte_record->fields.size(), 1u);
  ASSERT_EQ(burst_record->fields.size(), 1u);
  EXPECT_EQ(byte_record->fields[0].raw.wire_start,
            burst_record->fields[0].raw.wire_start);
  EXPECT_EQ(byte_record->fields[0].raw.wire_end,
            burst_record->fields[0].raw.wire_end);
  EXPECT_EQ(byte_record->end_marker.token.wire_start,
            burst_record->end_marker.token.wire_start);
}
