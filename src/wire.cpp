#include "stageflow/wire.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace stageflow {
namespace {

constexpr std::array<uint8_t, 4> kMagic{{'S', 'F', 'T', '1'}};
constexpr uint8_t kVersion = 1;

uint16_t readLe16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) |
         static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8u);
}

uint32_t readLe32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8u) |
         (static_cast<uint32_t>(p[2]) << 16u) |
         (static_cast<uint32_t>(p[3]) << 24u);
}

uint64_t readLe64(const uint8_t* p) {
  uint64_t value = 0;
  for (unsigned i = 0; i < 8; ++i) {
    value |= static_cast<uint64_t>(p[i]) << (8u * i);
  }
  return value;
}

bool hasMagic(const uint8_t* p) {
  return std::equal(kMagic.begin(), kMagic.end(), p);
}

}  // namespace

const char* stageStatusName(StageStatus value) {
  switch (value) {
    case StageStatus::Complete:
      return "COMPLETE";
    case StageStatus::MissingSegments:
      return "MISSING_SEGMENTS";
    case StageStatus::Unclosed:
      return "UNCLOSED";
    case StageStatus::InvalidEscape:
      return "INVALID_ESCAPE";
    case StageStatus::Malformed:
      return "MALFORMED";
  }
  return "MALFORMED";
}

uint32_t crc32(const uint8_t* data, size_t size) {
  static const std::array<uint32_t, 256> table = [] {
    std::array<uint32_t, 256> values{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int bit = 0; bit < 8; ++bit) {
        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
      }
      values[i] = c;
    }
    return values;
  }();

  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < size; ++i) {
    c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8u);
  }
  return c ^ 0xFFFFFFFFu;
}

PacketFramer::PacketFramer(PacketHandler on_packet, ErrorHandler on_error)
    : on_packet_(std::move(on_packet)), on_error_(std::move(on_error)) {
  packet_.resize(kMaxPacketBytes);
}

void PacketFramer::emitError(const std::string& kind, uint64_t offset,
                             const std::string& detail) {
  if (on_error_) {
    on_error_(FrameError{kind, offset, detail});
  }
}

void PacketFramer::rejectCandidate(const std::string& kind,
                                   const std::string& detail) {
  emitError(kind, packet_offset_, detail);
  reset();
}

bool PacketFramer::parseHeaderLength() {
  if (packet_len_ < 12) {
    return false;
  }
  if (!hasMagic(packet_.data())) {
    rejectCandidate("INVALID_MAGIC", "packet does not start with SFT1");
    return false;
  }
  if (packet_[4] != kVersion) {
    rejectCandidate("UNSUPPORTED_VERSION", "packet version is not 1");
    return false;
  }
  const uint16_t header_size = readLe16(packet_.data() + 6);
  const uint32_t packet_size = readLe32(packet_.data() + 8);
  if (header_size != kHeaderBytes) {
    rejectCandidate("INVALID_HEADER_SIZE", "header_size must be 48");
    return false;
  }
  if (packet_size < kHeaderBytes || packet_size > kMaxPacketBytes) {
    rejectCandidate("INVALID_PACKET_SIZE", "packet_size is outside 48..262144");
    return false;
  }
  target_size_ = packet_size;
  return true;
}

void PacketFramer::completePacket() {
  if (packet_len_ < kHeaderBytes) {
    rejectCandidate("TRUNCATED_HEADER", "packet shorter than 48-byte header");
    return;
  }
  if (!hasMagic(packet_.data()) || packet_[4] != kVersion) {
    rejectCandidate("INVALID_HEADER", "magic or version changed while buffering");
    return;
  }

  const uint16_t header_size = readLe16(packet_.data() + 6);
  const uint32_t packet_size = readLe32(packet_.data() + 8);
  const uint64_t stage_id = readLe64(packet_.data() + 12);
  const uint16_t segment_seq = readLe16(packet_.data() + 20);
  const uint16_t segment_count = readLe16(packet_.data() + 22);
  const uint64_t capture_time_ns = readLe64(packet_.data() + 24);
  const uint32_t payload_size = readLe32(packet_.data() + 32);
  const uint32_t expected_crc = readLe32(packet_.data() + 36);

  if (header_size != kHeaderBytes || packet_size != packet_len_ ||
      payload_size != packet_size - header_size) {
    rejectCandidate("INVALID_LENGTH", "header length fields disagree");
    return;
  }
  if (segment_count == 0 || segment_count > kMaxSegments ||
      segment_seq == 0 || segment_seq > segment_count) {
    rejectCandidate("INVALID_SEQUENCE", "segment sequence outside 1..count<=24");
    return;
  }
  const uint8_t* payload = packet_.data() + header_size;
  if (crc32(payload, payload_size) != expected_crc) {
    rejectCandidate("PACKET_CRC_MISMATCH", "payload CRC32 does not match");
    return;
  }

  if (on_packet_) {
    on_packet_(PacketView{
        packet_offset_,
        packet_offset_ + header_size,
        stage_id,
        segment_seq,
        segment_count,
        capture_time_ns,
        std::string_view(reinterpret_cast<const char*>(payload), payload_size),
    });
  }
  reset();
}

void PacketFramer::appendBytes(const uint8_t* data, size_t count) {
  std::memcpy(packet_.data() + packet_len_, data, count);
  packet_len_ += count;
}

void PacketFramer::feed(const uint8_t* data, size_t size) {
  if (size == 1) {
    if (!collecting_) {
      if (data[0] != kMagic[0]) {
        emitError("FRAME_GARBAGE", total_offset_, "1 byte without SFT1 magic");
        ++total_offset_;
        return;
      }
      collecting_ = true;
      packet_offset_ = total_offset_;
    }
    packet_[packet_len_++] = data[0];
    ++total_offset_;
    if (packet_len_ < 4) {
      if (!std::equal(packet_.begin(), packet_.begin() + packet_len_,
                      kMagic.begin())) {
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
    return;
  }

  size_t i = 0;
  while (i < size) {
    if (!collecting_) {
      const uint8_t* start = data + i;
      const uint8_t* end = data + size;
      const uint8_t* found = static_cast<const uint8_t*>(
          std::memchr(start, kMagic[0], static_cast<size_t>(end - start)));
      if (found == nullptr) {
        if (end != start) {
          emitError("FRAME_GARBAGE", total_offset_ + i,
                    std::to_string(static_cast<size_t>(end - start)) +
                        " bytes without SFT1 magic");
        }
        total_offset_ += static_cast<size_t>(end - start);
        break;
      }
      const size_t skipped = static_cast<size_t>(found - start);
      if (skipped != 0) {
        emitError("FRAME_GARBAGE", total_offset_ + i,
                  std::to_string(skipped) + " bytes without SFT1 magic");
      }
      i += skipped;
      total_offset_ += skipped;
      packet_offset_ = total_offset_;
      collecting_ = true;
    }

    if (!collecting_) {
      continue;
    }

    if (target_size_ == 0) {
      const size_t need = 12 - packet_len_;
      const size_t take = std::min(need, size - i);
      appendBytes(data + i, take);
      i += take;
      total_offset_ += take;
      if (packet_len_ < 4) {
        if (!std::equal(packet_.begin(), packet_.begin() + packet_len_,
                        kMagic.begin())) {
          rejectCandidate("INVALID_MAGIC", "prefix is not SFT1");
        }
        continue;
      }
      if (!hasMagic(packet_.data())) {
        rejectCandidate("INVALID_MAGIC", "packet does not start with SFT1");
        continue;
      }
      if (packet_len_ == 12) {
        parseHeaderLength();
      }
      continue;
    }

    const size_t need = target_size_ - packet_len_;
    const size_t take = std::min(need, size - i);
    appendBytes(data + i, take);
    i += take;
    total_offset_ += take;
    if (packet_len_ == target_size_) {
      completePacket();
    }
  }
}

void PacketFramer::finish() {
  if (collecting_ && packet_len_ != 0) {
    emitError("TRUNCATED_PACKET", packet_offset_,
              std::to_string(packet_len_) + " trailing bytes");
  }
  reset();
}

void PacketFramer::reset() {
  packet_len_ = 0;
  target_size_ = 0;
  collecting_ = false;
}

}  // namespace stageflow
