#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "stageflow/types.hpp"

namespace stageflow {

struct PacketView {
  uint64_t packet_offset = 0;
  uint64_t payload_offset = 0;
  uint64_t stage_id = 0;
  uint16_t segment_seq = 0;
  uint16_t segment_count = 0;
  uint64_t capture_time_ns = 0;
  std::string_view payload;
};

struct FrameError {
  std::string kind;
  uint64_t offset = 0;
  std::string detail;
};

uint32_t crc32(const uint8_t* data, size_t size);

class PacketFramer {
 public:
  using PacketHandler = std::function<void(const PacketView&)>;
  using ErrorHandler = std::function<void(const FrameError&)>;

  PacketFramer(PacketHandler on_packet, ErrorHandler on_error);

  void feed(const uint8_t* data, size_t size);
  void feedByte(uint8_t byte) {
    if (!collecting_) {
      if (byte != static_cast<uint8_t>('S')) {
        emitError("FRAME_GARBAGE", total_offset_, "1 byte without SFT1 magic");
        ++total_offset_;
        return;
      }
      collecting_ = true;
      packet_offset_ = total_offset_;
    }
    packet_[packet_len_++] = byte;
    ++total_offset_;
    if (packet_len_ < 4) {
      const size_t index = packet_len_ - 1;
      if (byte != static_cast<uint8_t>("SFT1"[index])) {
        rejectCandidate("INVALID_MAGIC", "prefix is not SFT1");
      }
      return;
    }
    if (target_size_ == 0) {
      if (packet_len_ == 12) {
        (void)parseHeaderLength();
      }
      return;
    }
    if (packet_len_ == target_size_) {
      completePacket();
    }
  }
  void finish();
  void reset();

  uint64_t consumedBytes() const { return total_offset_; }

 private:
  void appendBytes(const uint8_t* data, size_t count);
  bool parseHeaderLength();
  void completePacket();
  void rejectCandidate(const std::string& kind, const std::string& detail);
  void emitError(const std::string& kind, uint64_t offset, const std::string& detail);

  PacketHandler on_packet_;
  ErrorHandler on_error_;
  std::vector<uint8_t> packet_;
  size_t packet_len_ = 0;
  size_t target_size_ = 0;
  uint64_t packet_offset_ = 0;
  uint64_t total_offset_ = 0;
  bool collecting_ = false;
};

}  // namespace stageflow
