#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "railrect/stream_parser.hpp"

using namespace railrect;

namespace {

std::vector<CommandRecord> parse_stream(const std::string& stream, std::size_t chunk_size) {
  std::vector<CommandRecord> records;
  StreamParser parser([&](CommandRecord record) { records.push_back(std::move(record)); });
  const auto* data = reinterpret_cast<const std::uint8_t*>(stream.data());
  for (std::size_t offset = 0; offset < stream.size(); offset += chunk_size) {
    std::size_t size = std::min(chunk_size, stream.size() - offset);
    parser.feed(data + offset, size);
  }
  parser.finish();
  return records;
}

const char* kValidStream =
    "@RR1|id=RV-1|kind=REVEAL|category=SPEED_BLOCK|speed=120\n"
    "SECTION|id=S1|line=京沪线|from=北京\\u897f|to=廊坊|start=K102+300|end=K105+800\n"
    "BLOCK|id=B1|line=京沪线|from=廊坊|to=天津|start=K106+000|end=K108+500|reason=施工\n"
    "NOTE|text=跨块中文与转义\\u5907\\u6ce8\n"
    "@END|id=RV-1\n";

}  // namespace

TEST(ParserTest, ProducesIdenticalRecordsForAllChunkSizes) {
  const std::size_t sizes[] = {1, 16, 4096, 262144};
  std::vector<CommandRecord> baseline = parse_stream(kValidStream, 4096);
  ASSERT_EQ(baseline.size(), 1U);

  for (std::size_t chunk_size : sizes) {
    std::vector<CommandRecord> records = parse_stream(kValidStream, chunk_size);
    ASSERT_EQ(records.size(), 1U) << "chunk=" << chunk_size;
    const CommandRecord& command = records[0];
    EXPECT_EQ(command.command_id, "RV-1");
    EXPECT_EQ(command.status, kStatusOk);
    EXPECT_EQ(command.category, "SPEED_BLOCK");
    EXPECT_EQ(command.speed_kmh, 120);
    ASSERT_EQ(command.sections.size(), 1U);
    EXPECT_EQ(command.sections[0].from_station, "北京西");
    EXPECT_EQ(command.sections[0].to_station, "廊坊");
    EXPECT_EQ(command.sections[0].start_m, 102300);
    EXPECT_EQ(command.sections[0].end_m, 105800);
    EXPECT_EQ(command.sections[0].speed_kmh, 120);
    ASSERT_EQ(command.blocks.size(), 1U);
    EXPECT_EQ(command.blocks[0].reason, "施工");
    EXPECT_EQ(command.note, "跨块中文与转义备注");
    EXPECT_EQ(command.start_offset, 0U);
    EXPECT_EQ(command.end_offset, std::string(kValidStream).size());

    const CommandRecord& base = baseline[0];
    EXPECT_EQ(command.sections[0].from_station, base.sections[0].from_station);
    EXPECT_EQ(command.sections[0].start_m, base.sections[0].start_m);
    EXPECT_EQ(command.note, base.note);
  }
}

TEST(ParserTest, LocatesIllegalEscapeAtBackslashByte) {
  std::string stream =
      "@RR1|id=BAD-ESC|kind=REVEAL|category=SPEED_LIMIT|speed=100\n"
      "SECTION|id=S1|line=京沪线|from=bad\\qstation|to=廊坊|start=K1+000|end=K2+000\n"
      "@END|id=BAD-ESC\n";
  std::size_t expected_offset = stream.find("\\q");
  ASSERT_NE(expected_offset, std::string::npos);

  std::vector<CommandRecord> records = parse_stream(stream, 1);
  ASSERT_EQ(records.size(), 1U);
  const CommandRecord& command = records[0];
  EXPECT_EQ(command.status, kStatusBadEscape);
  EXPECT_TRUE(command.has_error_offset);
  EXPECT_EQ(command.error_offset, static_cast<std::uint64_t>(expected_offset));
  ASSERT_FALSE(command.findings.empty());
  EXPECT_EQ(command.findings[0].category, kStatusBadEscape);
}

TEST(ParserTest, LocatesInvalidSectionListAtLineStart) {
  std::string stream =
      "@RR1|id=BAD-SEC|kind=REVEAL|category=SPEED_LIMIT|speed=100\n"
      "SECTION|id=S1|line=京沪线|from=北京|to=廊坊|start=not-mileage|end=K2+000\n"
      "@END|id=BAD-SEC\n";
  std::size_t line_start = stream.find("SECTION|");
  ASSERT_NE(line_start, std::string::npos);

  std::vector<CommandRecord> records = parse_stream(stream, 16);
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].status, kStatusBadSections);
  EXPECT_EQ(records[0].error_offset, static_cast<std::uint64_t>(line_start));
}

TEST(ParserTest, ReportsUnclosedTailCommandAtItsStart) {
  std::string stream =
      "@RR1|id=OPEN|kind=REVEAL|category=SPEED_LIMIT|speed=80\n"
      "SECTION|id=S1|line=京广线|from=北京|to=石家庄|start=K0+000|end=K277+000\n";
  std::vector<CommandRecord> records = parse_stream(stream, 4096);
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].status, kStatusUnclosed);
  EXPECT_EQ(records[0].error_offset, 0U);
  EXPECT_EQ(records[0].start_offset, 0U);
}

TEST(ParserTest, KeepsAdjacentCommandBoundariesSeparate) {
  std::string stream =
      "@RR1|id=A|kind=REVEAL|category=SPEED_LIMIT|speed=100\n"
      "SECTION|id=S1|line=A线|from=甲|to=乙|start=K0+000|end=K1+000\n"
      "@END|id=A\n"
      "@RR1|id=B|kind=CORRECTION\n"
      "EVENT|op=CORRECT|target=A|field=SPEED_KMH|value=90\n"
      "@END|id=B\n";
  std::vector<CommandRecord> records = parse_stream(stream, 1);
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].command_id, "A");
  EXPECT_EQ(records[1].command_id, "B");
  ASSERT_EQ(records[1].events.size(), 1U);
  EXPECT_EQ(records[1].events[0].target, "A");
  EXPECT_EQ(records[1].events[0].field, "speed_kmh");
}
