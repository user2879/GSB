#pragma once

#include "gsb/raster.hpp"
#include "gsb/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace gsb {

enum class PathOpcode : uint8_t {
  End = 0x00,
  MoveAbsolute = 0x01,
  LineAbsolute = 0x02,
  MoveRelative = 0x03,
  LineRelative = 0x04,
  Close = 0x05,
  Empty = 0x06,
  RepeatPrevious = 0x07,
};

struct PathDecodeResult {
  RecordState state = RecordState::Complete;
  PathDecodeStats stats;
  MaskSummary mask;
  bool geometry_reliable = true;
  bool saw_invalid = false;
  std::string detail;
  std::vector<std::string> flags;
};

PathDecodeResult decodeAndRasterize(const std::vector<uint8_t>& path,
                                    uint32_t declared_points, uint32_t width,
                                    uint32_t height);

std::vector<uint8_t> encodeUnsignedVarint(uint64_t value);
std::vector<uint8_t> encodeSignedVarint(int64_t value);

}
