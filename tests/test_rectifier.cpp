#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "railrect/rectifier.hpp"
#include "railrect/stream_parser.hpp"

using namespace railrect;

namespace {

Rectifier rectify(const std::string& stream) {
  Rectifier rectifier;
  StreamParser parser([&](CommandRecord record) { rectifier.submit(std::move(record)); });
  parser.feed(reinterpret_cast<const std::uint8_t*>(stream.data()), stream.size());
  parser.finish();
  return rectifier;
}

const char* kSettlementStream =
    "@RR1|id=RV-100|kind=REVEAL|category=SPEED_LIMIT|speed=120\n"
    "SECTION|id=S1|line=京沪线|from=北京南|to=廊坊|start=K102+300|end=K105+800\n"
    "@END|id=RV-100\n"
    "@RR1|id=EV-COR-1|kind=CORRECTION\n"
    "EVENT|seq=1|op=CORRECT|target=RV-100|field=SPEED_KMH|value=80\n"
    "@END|id=EV-COR-1\n"
    "@RR1|id=EV-CAN-1|kind=CANCELLATION\n"
    "EVENT|seq=1|op=REVOKE|target=RV-100|reason=作废\n"
    "@END|id=EV-CAN-1\n"
    "@RR1|id=RV-100|kind=REVEAL|category=SPEED_LIMIT|speed=90\n"
    "SECTION|id=S2|line=京沪线|from=廊坊|to=天津西|start=K106+000|end=K112+400\n"
    "@END|id=RV-100\n"
    "@RR1|id=RV-200|kind=REVEAL|category=SPEED_LIMIT|speed=70\n"
    "@END|id=RV-200\n";

}  // namespace

TEST(RectifierTest, CorrectionRevocationAndDuplicateReregistrationSettleFinally) {
  Rectifier rectifier = rectify(kSettlementStream);
  const auto& commands = rectifier.commands();
  ASSERT_EQ(commands.size(), 5U);

  EXPECT_EQ(commands[0].disposition, "SUPERSEDED_AFTER_REVOCATION");
  EXPECT_FALSE(commands[0].effective);
  EXPECT_EQ(commands[0].speed_kmh, 80);

  EXPECT_EQ(commands[1].disposition, "CORRECTION_APPLIED");
  EXPECT_TRUE(commands[1].events[0].applied);

  EXPECT_EQ(commands[2].disposition, "REVOCATION_APPLIED");
  EXPECT_TRUE(commands[2].events[0].applied);

  EXPECT_EQ(commands[3].command_id, "RV-100");
  EXPECT_EQ(commands[3].disposition, "EFFECTIVE");
  EXPECT_TRUE(commands[3].effective);
  EXPECT_EQ(commands[3].speed_kmh, 90);
  ASSERT_EQ(commands[3].sections.size(), 1U);
  EXPECT_EQ(commands[3].sections[0].section_id, "S2");

  EXPECT_EQ(commands[4].command_id, "RV-200");
  EXPECT_EQ(commands[4].disposition, "HEADER_ONLY_EFFECTIVE");
  EXPECT_TRUE(commands[4].effective);
  EXPECT_TRUE(commands[4].sections.empty());

  std::vector<const CommandRecord*> dispatch = rectifier.dispatch_entries();
  ASSERT_EQ(dispatch.size(), 2U);
  EXPECT_EQ(dispatch[0]->command_id, "RV-100");
  EXPECT_EQ(dispatch[0]->speed_kmh, 90);
  EXPECT_EQ(dispatch[1]->command_id, "RV-200");

  int rv100_rows = 0;
  int active_rv100 = 0;
  for (const CommandRecord& command : commands) {
    if (command.command_id == "RV-100" && command.kind == "REVEAL") ++rv100_rows;
    if (command.command_id == "RV-100" && command.effective) ++active_rv100;
  }
  EXPECT_EQ(rv100_rows, 2);
  EXPECT_EQ(active_rv100, 1);
}

TEST(RectifierTest, UnknownCorrectionTargetGivesExplicitManualConclusion) {
  std::string stream =
      "@RR1|id=EV-MISS|kind=CORRECTION\n"
      "EVENT|op=CORRECT|target=RV-NOPE|field=SPEED_KMH|value=60\n"
      "@END|id=EV-MISS\n";
  Rectifier rectifier = rectify(stream);
  const auto& commands = rectifier.commands();
  ASSERT_EQ(commands.size(), 1U);
  EXPECT_EQ(commands[0].status, kStatusOk);
  EXPECT_EQ(commands[0].disposition, "CORRECTION_TARGET_MISSING");
  EXPECT_TRUE(commands[0].needs_manual_review);
  EXPECT_FALSE(commands[0].events[0].applied);
  EXPECT_TRUE(rectifier.dispatch_entries().empty());
}

TEST(RectifierTest, DamagedCommandDoesNotMutatePriorCompleteCommand) {
  std::string stream =
      "@RR1|id=GOOD|kind=REVEAL|category=SPEED_LIMIT|speed=100\n"
      "SECTION|id=S1|line=A线|from=甲|to=乙|start=K0+000|end=K1+000\n"
      "@END|id=GOOD\n"
      "@RR1|id=BAD|kind=REVEAL|category=SPEED_LIMIT|speed=100\n"
      "SECTION|id=S1|line=A线|from=bad\\q|to=乙|start=K0+000|end=K1+000\n"
      "@END|id=BAD\n";
  Rectifier rectifier = rectify(stream);
  const auto& commands = rectifier.commands();
  ASSERT_EQ(commands.size(), 2U);
  EXPECT_EQ(commands[0].disposition, "EFFECTIVE");
  EXPECT_TRUE(commands[0].effective);
  EXPECT_EQ(commands[1].status, kStatusBadEscape);
  EXPECT_EQ(commands[1].disposition, "MANUAL_REVIEW_ILLEGAL_ESCAPE");
  std::vector<const CommandRecord*> dispatch = rectifier.dispatch_entries();
  ASSERT_EQ(dispatch.size(), 1U);
  EXPECT_EQ(dispatch[0]->command_id, "GOOD");
}
