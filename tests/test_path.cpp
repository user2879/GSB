#include "gsb/path.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {

void op(std::vector<uint8_t>& path, gsb::PathOpcode opcode, uint64_t count) {
  path.push_back(static_cast<uint8_t>(opcode));
  const auto encoded = gsb::encodeUnsignedVarint(count);
  path.insert(path.end(), encoded.begin(), encoded.end());
}

void point(std::vector<uint8_t>& path, int64_t x, int64_t y) {
  const auto px = gsb::encodeSignedVarint(x);
  const auto py = gsb::encodeSignedVarint(y);
  path.insert(path.end(), px.begin(), px.end());
  path.insert(path.end(), py.begin(), py.end());
}

gsb::PathDecodeResult decode(const std::vector<uint8_t>& path,
                             uint32_t declared_points) {
  return gsb::decodeAndRasterize(path, declared_points, 32, 32);
}

}

TEST(PathTest, SeparateSubpathsAreNotConnected) {
  std::vector<uint8_t> path;
  op(path, gsb::PathOpcode::MoveAbsolute, 1);
  point(path, 1, 2);
  op(path, gsb::PathOpcode::LineAbsolute, 1);
  point(path, 5, 2);
  op(path, gsb::PathOpcode::MoveAbsolute, 1);
  point(path, 20, 20);
  op(path, gsb::PathOpcode::LineAbsolute, 1);
  point(path, 24, 20);

  const auto result = decode(path, 4);
  EXPECT_EQ(result.state, gsb::RecordState::Complete);
  EXPECT_EQ(result.stats.subpaths, 2u);
  EXPECT_EQ(result.mask.valid_pixels, 10u);
  EXPECT_EQ(result.mask.bbox.min_x, 1);
  EXPECT_EQ(result.mask.bbox.min_y, 2);
  EXPECT_EQ(result.mask.bbox.max_x, 24);
  EXPECT_EQ(result.mask.bbox.max_y, 20);
}

TEST(PathTest, ClosingAnAlreadyReturnedPathAddsNoFillOrDuplicatePixels) {
  std::vector<uint8_t> path;
  op(path, gsb::PathOpcode::MoveAbsolute, 1);
  point(path, 1, 1);
  op(path, gsb::PathOpcode::LineAbsolute, 1);
  point(path, 5, 1);
  path.push_back(static_cast<uint8_t>(gsb::PathOpcode::Close));

  const auto result = decode(path, 2);
  EXPECT_EQ(result.state, gsb::RecordState::Complete);
  EXPECT_EQ(result.stats.closed_subpaths, 1u);
  EXPECT_EQ(result.mask.valid_pixels, 5u);
  EXPECT_EQ(result.mask.bbox.min_x, 1);
  EXPECT_EQ(result.mask.bbox.max_x, 5);
  EXPECT_EQ(result.mask.bbox.min_y, 1);
  EXPECT_EQ(result.mask.bbox.max_y, 1);
}

TEST(PathTest, IntegerGridEndpointsDoNotShift) {
  std::vector<uint8_t> path;
  op(path, gsb::PathOpcode::MoveAbsolute, 1);
  point(path, 0, 0);
  op(path, gsb::PathOpcode::LineAbsolute, 1);
  point(path, 31, 0);

  const auto result = decode(path, 2);
  EXPECT_EQ(result.state, gsb::RecordState::Complete);
  EXPECT_EQ(result.mask.bbox.min_x, 0);
  EXPECT_EQ(result.mask.bbox.max_x, 31);
  EXPECT_EQ(result.mask.bbox.min_y, 0);
  EXPECT_EQ(result.mask.bbox.max_y, 0);
  EXPECT_EQ(result.mask.valid_pixels, 32u);
}

TEST(PathTest, SinglePointSubpathHasExplicitState) {
  std::vector<uint8_t> path;
  op(path, gsb::PathOpcode::MoveAbsolute, 1);
  point(path, 7, 8);

  const auto result = decode(path, 1);
  EXPECT_EQ(result.state, gsb::RecordState::SinglePointSubpath);
  EXPECT_EQ(result.stats.single_point_subpaths, 1u);
  EXPECT_EQ(result.mask.valid_pixels, 1u);
}

TEST(PathTest, EmptyOperationHasExplicitState) {
  std::vector<uint8_t> path = {static_cast<uint8_t>(gsb::PathOpcode::Empty)};
  const auto result = decode(path, 0);
  EXPECT_EQ(result.state, gsb::RecordState::EmptyOperation);
  EXPECT_EQ(result.stats.empty_operations, 1u);
  EXPECT_EQ(result.mask.valid_pixels, 0u);
}

TEST(PathTest, DeclaredPointMismatchUsesActualGeometryButFailsState) {
  std::vector<uint8_t> path;
  op(path, gsb::PathOpcode::MoveAbsolute, 1);
  point(path, 2, 2);
  op(path, gsb::PathOpcode::LineAbsolute, 1);
  point(path, 4, 2);

  const auto result = decode(path, 3);
  EXPECT_EQ(result.state, gsb::RecordState::DeclaredPointMismatch);
  EXPECT_EQ(result.stats.declared_points, 3u);
  EXPECT_EQ(result.stats.actual_points, 2u);
  EXPECT_EQ(result.mask.valid_pixels, 3u);
}

TEST(PathTest, OmittedRepeatedCommandIsRenderedAndFlagged) {
  std::vector<uint8_t> path;
  op(path, gsb::PathOpcode::MoveAbsolute, 3);
  point(path, 1, 1);
  point(path, 4, 1);
  point(path, 4, 4);
  const auto result = decode(path, 3);
  EXPECT_EQ(result.state, gsb::RecordState::Complete);
  EXPECT_EQ(result.stats.implicit_commands, 2u);
  EXPECT_NE(std::find(result.flags.begin(), result.flags.end(), "IMPLICIT_COMMAND"),
            result.flags.end());

  std::vector<uint8_t> repeated;
  op(repeated, gsb::PathOpcode::MoveAbsolute, 1);
  point(repeated, 10, 10);
  op(repeated, gsb::PathOpcode::LineRelative, 1);
  point(repeated, 2, 0);
  op(repeated, gsb::PathOpcode::RepeatPrevious, 1);
  point(repeated, 0, 2);
  const auto second = decode(repeated, 3);
  EXPECT_EQ(second.state, gsb::RecordState::Complete);
  EXPECT_EQ(second.stats.actual_points, 3u);
  EXPECT_EQ(second.stats.implicit_commands, 1u);
  EXPECT_EQ(second.mask.valid_pixels, 5u);
}

TEST(PathTest, InvalidOpcodeNeverProducesReliableGeometry) {
  std::vector<uint8_t> path = {0x7Fu};
  const auto result = decode(path, 0);
  EXPECT_EQ(result.state, gsb::RecordState::InvalidPath);
  EXPECT_FALSE(result.geometry_reliable);
}
