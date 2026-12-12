#include "gsb/wire.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {

std::vector<uint8_t> makeFrame(gsb::FrameType type, uint64_t id, uint32_t a,
                               uint32_t b,
                               const std::vector<uint8_t>& payload) {
  const uint32_t payload_crc = gsb::crc32(payload.data(), payload.size());
  const auto header = gsb::encodeFrameHeader(
      type, 0, id, static_cast<uint32_t>(payload.size()), a, b, payload_crc);
  std::vector<uint8_t> frame(header.begin(), header.end());
  for (uint8_t byte : payload) {
    frame.push_back(byte);
  }
  return frame;
}

std::vector<uint8_t> concatenate(const std::vector<std::vector<uint8_t>>& frames) {
  std::vector<uint8_t> bytes;
  for (const auto& frame : frames) {
    bytes.insert(bytes.end(), frame.begin(), frame.end());
  }
  return bytes;
}

TEST(WireTest, ParsesFramesAcrossEveryReadBoundary) {
  const std::vector<std::vector<uint8_t>> frames = {
      makeFrame(gsb::FrameType::Metadata, 7, 5, 19, {}),
      makeFrame(gsb::FrameType::PathChunk, 7, 0, 0, {1, 2, 3, 4, 5}),
      makeFrame(gsb::FrameType::PathChunk, 9, 0, 0, {9, 8, 7}),
  };
  const std::vector<uint8_t> stream = concatenate(frames);

  for (size_t chunk : {size_t{1}, size_t{2}, size_t{7}, size_t{39}, size_t{64},
                       stream.size()}) {
    std::vector<gsb::Frame> parsed;
    std::vector<gsb::FrameError> errors;
    gsb::FrameParser parser(
        [&](gsb::Frame&& frame) { parsed.push_back(std::move(frame)); },
        [&](const gsb::FrameError& error) { errors.push_back(error); });
    for (size_t offset = 0; offset < stream.size(); offset += chunk) {
      const size_t count = std::min(chunk, stream.size() - offset);
      parser.feed(stream.data() + offset, count);
    }
    parser.finish();
    ASSERT_TRUE(errors.empty());
    ASSERT_EQ(parsed.size(), frames.size());
    EXPECT_EQ(parsed[0].type, gsb::FrameType::Metadata);
    EXPECT_EQ(parsed[0].record_id, 7u);
    EXPECT_EQ(parsed[0].a, 5u);
    EXPECT_EQ(parsed[0].b, 19u);
    EXPECT_EQ(parsed[1].payload, (std::vector<uint8_t>{1, 2, 3, 4, 5}));
    EXPECT_EQ(parsed[2].record_id, 9u);
    EXPECT_EQ(parsed[2].payload, (std::vector<uint8_t>{9, 8, 7}));
  }
}

TEST(WireTest, ReportsTrailingFrameWithKnownRecordId) {
  std::vector<uint8_t> bytes =
      makeFrame(gsb::FrameType::PathChunk, 42, 0, 0, {1, 2, 3, 4, 5, 6, 7, 8});
  bytes.resize(bytes.size() - 3);
  std::vector<gsb::FrameError> errors;
  gsb::FrameParser parser([](gsb::Frame&&) {},
                          [&](const gsb::FrameError& error) {
                            errors.push_back(error);
                          });
  parser.feed(bytes.data(), bytes.size());
  parser.finish();
  ASSERT_EQ(errors.size(), 1u);
  EXPECT_EQ(errors[0].category, "TRAILING_TRUNCATED_FRAME");
  EXPECT_TRUE(errors[0].has_record_id);
  EXPECT_EQ(errors[0].record_id, 42u);
}

TEST(WireTest, RejectsPayloadCrcMismatch) {
  std::vector<uint8_t> frame =
      makeFrame(gsb::FrameType::PathChunk, 3, 0, 0, {1, 2, 3});
  frame[gsb::kFrameHeaderBytes] ^= 0x7Fu;
  std::vector<gsb::FrameError> errors;
  gsb::FrameParser parser([](gsb::Frame&&) {},
                          [&](const gsb::FrameError& error) {
                            errors.push_back(error);
                          });
  parser.feed(frame.data(), frame.size());
  parser.finish();
  ASSERT_EQ(errors.size(), 1u);
  EXPECT_EQ(errors[0].category, "PAYLOAD_CRC_MISMATCH");
}

}
