#pragma once

#include "gsb/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace gsb {

constexpr uint32_t kWireVersion = 1;
constexpr uint32_t kFrameHeaderBytes = 40;

struct Frame {
  FrameType type = FrameType::Metadata;
  uint8_t flags = 0;
  uint64_t record_id = 0;
  uint32_t payload_size = 0;
  uint32_t a = 0;
  uint32_t b = 0;
  uint64_t stream_offset = 0;
  uint64_t payload_offset = 0;
  std::vector<uint8_t> payload;
};

struct FrameError {
  std::string category;
  std::string detail;
  uint64_t stream_offset = 0;
  uint64_t record_id = 0;
  bool has_record_id = false;
  bool trailing = false;
};

uint32_t crc32(const uint8_t* data, size_t size);

std::array<uint8_t, kFrameHeaderBytes> encodeFrameHeader(
    FrameType type, uint8_t flags, uint64_t record_id, uint32_t payload_size,
    uint32_t a, uint32_t b, uint32_t payload_crc);

class FrameParser {
 public:
  using FrameHandler = std::function<void(Frame&&)>;
  using ErrorHandler = std::function<void(const FrameError&)>;

  FrameParser(FrameHandler on_frame, ErrorHandler on_error);

  void feed(const uint8_t* data, size_t size);
  void finish();
  uint64_t consumedBytes() const { return buffer_base_ + head_; }
  uint64_t frameCount() const { return frame_count_; }

 private:
  bool parseHeader(const uint8_t* data, uint64_t stream_offset,
                   uint32_t& total_size, Frame& frame,
                   FrameError& error) const;
  void report(FrameError error);
  void compact();

  FrameHandler on_frame_;
  ErrorHandler on_error_;
  std::vector<uint8_t> buffer_;
  size_t head_ = 0;
  uint64_t buffer_base_ = 0;
  uint64_t frame_count_ = 0;
  bool finished_ = false;
};

}
