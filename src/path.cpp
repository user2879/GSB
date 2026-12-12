#include "gsb/path.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

namespace gsb {
namespace {

class Reader {
 public:
  explicit Reader(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}

  bool done() const { return offset_ >= bytes_.size(); }
  size_t remaining() const { return bytes_.size() - offset_; }

  bool readByte(uint8_t& value) {
    if (done()) {
      return false;
    }
    value = bytes_[offset_++];
    return true;
  }

  bool readUnsigned(uint64_t& value) {
    value = 0;
    unsigned shift = 0;
    for (unsigned i = 0; i < 10; ++i) {
      uint8_t byte = 0;
      if (!readByte(byte)) {
        return false;
      }
      if (i == 9 && (byte & 0x7Fu) > 1u) {
        return false;
      }
      value |= static_cast<uint64_t>(byte & 0x7Fu) << shift;
      if ((byte & 0x80u) == 0) {
        return true;
      }
      shift += 7;
    }
    return false;
  }

  bool readSigned(int64_t& value) {
    uint64_t encoded = 0;
    if (!readUnsigned(encoded)) {
      return false;
    }
    const uint64_t sign = 0ull - (encoded & 1ull);
    value = static_cast<int64_t>((encoded >> 1u) ^ sign);
    return true;
  }

 private:
  const std::vector<uint8_t>& bytes_;
  size_t offset_ = 0;
};

struct PointState {
  int64_t x = 0;
  int64_t y = 0;
  bool has_current = false;
  bool active = false;
  int64_t start_x = 0;
  int64_t start_y = 0;
  uint64_t point_count = 0;
  bool closed = false;
};

void addFlag(std::vector<std::string>& flags, const std::string& flag) {
  if (std::find(flags.begin(), flags.end(), flag) == flags.end()) {
    flags.push_back(flag);
  }
}

bool addSigned(int64_t base, int64_t delta, int64_t& result) {
  return !__builtin_add_overflow(base, delta, &result);
}

void finishSubpath(PathDecodeResult& result, BitMask& mask, PointState& state) {
  if (!state.active) {
    return;
  }
  ++result.stats.subpaths;
  if (state.point_count == 1) {
    ++result.stats.single_point_subpaths;
    addFlag(result.flags, "SINGLE_POINT_SUBPATH");
    mask.set(state.start_x, state.start_y);
  }
  state.active = false;
  state.closed = false;
  state.point_count = 0;
}

}

std::vector<uint8_t> encodeUnsignedVarint(uint64_t value) {
  std::vector<uint8_t> out;
  do {
    uint8_t byte = static_cast<uint8_t>(value & 0x7Fu);
    value >>= 7u;
    if (value != 0) {
      byte |= 0x80u;
    }
    out.push_back(byte);
  } while (value != 0);
  return out;
}

std::vector<uint8_t> encodeSignedVarint(int64_t value) {
  const uint64_t bits = static_cast<uint64_t>(value);
  const uint64_t encoded = (bits << 1u) ^ (0ull - (bits >> 63u));
  return encodeUnsignedVarint(encoded);
}

PathDecodeResult decodeAndRasterize(const std::vector<uint8_t>& path,
                                    uint32_t declared_points, uint32_t width,
                                    uint32_t height) {
  PathDecodeResult result;
  result.stats.declared_points = declared_points;
  result.stats.actual_points = 0;
  BitMask mask(width, height);
  Reader reader(path);
  PointState point;

  bool ended = false;
  bool previous_is_pair_command = false;
  bool previous_was_relative = false;

  const auto invalid = [&](const std::string& detail) {
    result.saw_invalid = true;
    result.geometry_reliable = false;
    if (result.detail.empty()) {
      result.detail = detail;
    }
    addFlag(result.flags, "INVALID_PATH");
  };

  const auto emitPoint = [&](int64_t x, int64_t y) {
    if (!point.active) {
      point.active = true;
      point.closed = false;
      point.start_x = x;
      point.start_y = y;
      point.point_count = 1;
      point.x = x;
      point.y = y;
      point.has_current = true;
      return;
    }
    mask.line(point.x, point.y, x, y);
      point.x = x;
      point.y = y;
      point.has_current = true;
    ++point.point_count;
  };

  const auto movePoint = [&](int64_t x, int64_t y) {
    finishSubpath(result, mask, point);
    point.active = true;
    point.closed = false;
    point.start_x = x;
    point.start_y = y;
    point.x = x;
    point.y = y;
    point.has_current = true;
    point.point_count = 1;
  };

  const auto runPairs = [&](uint8_t opcode, uint64_t count) -> bool {
    if (count == 0) {
      ++result.stats.empty_operations;
      addFlag(result.flags, "EMPTY_OPERATION");
      return true;
    }
    if (count > 50'000'000ull) {
      invalid("coordinate count exceeds safety limit");
      return false;
    }
    const bool is_move = opcode == static_cast<uint8_t>(PathOpcode::MoveAbsolute) ||
                         opcode == static_cast<uint8_t>(PathOpcode::MoveRelative);
    const bool is_relative =
        opcode == static_cast<uint8_t>(PathOpcode::MoveRelative) ||
        opcode == static_cast<uint8_t>(PathOpcode::LineRelative);
    if (!is_move && !point.active) {
      invalid("line operation without an active subpath");
      return false;
    }

    for (uint64_t i = 0; i < count; ++i) {
      int64_t dx = 0;
      int64_t dy = 0;
      if (!reader.readSigned(dx) || !reader.readSigned(dy)) {
        invalid("truncated coordinate pair");
        return false;
      }
      ++result.stats.actual_points;
      int64_t x = dx;
      int64_t y = dy;
      if (is_relative) {
        const int64_t base_x = point.has_current ? point.x : 0;
        const int64_t base_y = point.has_current ? point.y : 0;
        if (!addSigned(base_x, dx, x) || !addSigned(base_y, dy, y)) {
          invalid("coordinate accumulation overflow");
          return false;
        }
      }
      if (is_move && i == 0) {
        movePoint(x, y);
      } else {
        if (is_move) {
          ++result.stats.implicit_commands;
          addFlag(result.flags, "IMPLICIT_COMMAND");
        }
        emitPoint(x, y);
      }
    }
    previous_is_pair_command = true;
    previous_was_relative = is_relative;
    return true;
  };

  while (!reader.done()) {
    uint8_t opcode = 0;
    if (!reader.readByte(opcode)) {
      break;
    }
    ++result.stats.operations;
    if (ended) {
      invalid("bytes after END operation");
      break;
    }
    switch (static_cast<PathOpcode>(opcode)) {
      case PathOpcode::End:
        result.stats.saw_end = true;
        ended = true;
        previous_is_pair_command = false;
        break;
      case PathOpcode::MoveAbsolute:
      case PathOpcode::LineAbsolute:
      case PathOpcode::MoveRelative:
      case PathOpcode::LineRelative:
      case PathOpcode::RepeatPrevious: {
        uint64_t count = 0;
        if (!reader.readUnsigned(count)) {
          invalid("truncated operation count");
          break;
        }
        uint8_t effective = opcode;
        if (opcode == static_cast<uint8_t>(PathOpcode::RepeatPrevious)) {
          if (!previous_is_pair_command) {
            invalid("repeat-previous without a previous pair command");
            break;
          }
          ++result.stats.implicit_commands;
          addFlag(result.flags, "IMPLICIT_COMMAND");
          effective = previous_was_relative
                          ? static_cast<uint8_t>(PathOpcode::LineRelative)
                          : static_cast<uint8_t>(PathOpcode::LineAbsolute);
        }
        if (!runPairs(effective, count)) {
          goto decode_done;
        }
        break;
      }
      case PathOpcode::Close:
        if (!point.active) {
          invalid("close operation without an active subpath");
          break;
        }
        if (point.point_count > 1 &&
            (point.x != point.start_x || point.y != point.start_y)) {
          mask.line(point.x, point.y, point.start_x, point.start_y);
        }
        point.x = point.start_x;
        point.y = point.start_y;
        point.closed = true;
        ++result.stats.closed_subpaths;
        addFlag(result.flags, "CLOSED_SUBPATH");
        finishSubpath(result, mask, point);
        previous_is_pair_command = false;
        break;
      case PathOpcode::Empty:
        ++result.stats.empty_operations;
        addFlag(result.flags, "EMPTY_OPERATION");
        break;
      default:
        invalid("unknown path opcode " + std::to_string(opcode));
        break;
    }
    if (result.saw_invalid) {
      break;
    }
  }

decode_done:
  finishSubpath(result, mask, point);
  if (result.stats.actual_points == 0 && result.stats.empty_operations == 0) {
    ++result.stats.empty_operations;
    addFlag(result.flags, "EMPTY_OPERATION");
  }
  if (result.stats.actual_points != result.stats.declared_points) {
    addFlag(result.flags, "DECLARED_POINT_MISMATCH");
  }

  result.mask = mask.summary();
  if (result.saw_invalid) {
    result.state = RecordState::InvalidPath;
  } else if (result.stats.actual_points != result.stats.declared_points) {
    result.state = RecordState::DeclaredPointMismatch;
  } else if (result.stats.single_point_subpaths != 0) {
    result.state = RecordState::SinglePointSubpath;
  } else if (result.stats.empty_operations != 0) {
    result.state = RecordState::EmptyOperation;
  } else {
    result.state = RecordState::Complete;
  }
  return result;
}

}
