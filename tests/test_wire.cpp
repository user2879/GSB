#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "stageflow/rectifier.hpp"
#include "test_support.hpp"

namespace {

std::vector<test_support::PacketSpec> splitEverywhereStage() {
  const std::string payload =
      "BEGIN name=\"阶段\\u4e00\" time=100\n"
      "FIELD name=\"高度\" value=\"跨包\\n稳定\" unit=\"米\"\n"
      "FIELD name=\"x\" value=\"1\"\n"
      "END time=200\n";
  const size_t first = 2;  // inside BEGIN
  const size_t second = payload.find("\\u4e00") + 3;  // inside \uXXXX
  const size_t third = payload.find("跨包") + 2;  // inside UTF-8 Chinese
  const size_t fourth = payload.find("END") + 1;  // inside END
  return {
      {7, 1, 5, 1000, payload.substr(0, first)},
      {7, 2, 5, 2000, payload.substr(first, second - first)},
      {7, 3, 5, 3000, payload.substr(second, third - second)},
      {7, 4, 5, 4000, payload.substr(third, fourth - third)},
      {7, 5, 5, 5000, payload.substr(fourth)},
  };
}

}  // namespace

TEST(WireFramer, PacketBoundariesDoNotChangeTheStage) {
  const auto packets = splitEverywhereStage();
  const auto stream = test_support::concatPackets(packets);

  std::vector<stageflow::StageQuery> queries;
  for (size_t chunk : {size_t{1}, size_t{32}, size_t{256 * 1024}}) {
    stageflow::Rectifier rectifier;
    test_support::feedChunked(&rectifier, stream, chunk);
    ASSERT_EQ(rectifier.orderedRecords().size(), 1u);
    const auto* record = test_support::findRecord(rectifier, 7);
    ASSERT_NE(record, nullptr);
    EXPECT_EQ(record->status, stageflow::StageStatus::Complete);
    EXPECT_EQ(record->stage_name, "阶段一");
    ASSERT_EQ(record->fields.size(), 2u);
    EXPECT_EQ(rectifier.materializeField(*record, record->fields[0]).value,
              "跨包\n稳定");
    EXPECT_EQ(rectifier.findings().size(), 0u);
    queries.push_back(rectifier.query(7));
  }

  ASSERT_EQ(queries.size(), 3u);
  EXPECT_EQ(queries[0].stage_name, queries[1].stage_name);
  EXPECT_EQ(queries[0].fields.size(), queries[2].fields.size());
  EXPECT_EQ(queries[0].fields[0].value, queries[2].fields[0].value);
  EXPECT_EQ(queries[0].start_marker.token.wire_start,
            queries[2].start_marker.token.wire_start);
}

TEST(WireFramer, CrcMismatchIsExplicitAndDoesNotCreateAStage) {
  const auto packet = test_support::packetBytes(
      test_support::PacketSpec{9, 1, 1, 1, "BEGIN name=\"a\" time=1\nEND time=2\n"},
      true);
  stageflow::Rectifier rectifier;
  test_support::feedChunked(&rectifier, packet, 7);
  EXPECT_TRUE(rectifier.orderedRecords().empty());
  ASSERT_EQ(rectifier.findings().size(), 1u);
  EXPECT_EQ(rectifier.findings()[0].kind, "PACKET_CRC_MISMATCH");
  EXPECT_EQ(rectifier.findings()[0].offset, 0u);
}
