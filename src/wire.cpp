#include "gsb/wire.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace gsb {
namespace {

constexpr std::array<uint8_t, 4> kMagic{{'G', 'S', 'B', '1'}};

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

void writeLe32(uint8_t* p, uint32_t value) {
  p[0] = static_cast<uint8_t>(value);
  p[1] = static_cast<uint8_t>(value >> 8u);
  p[2] = static_cast<uint8_t>(value >> 16u);
  p[3] = static_cast<uint8_t>(value >> 24u);
}

void writeLe64(uint8_t* p, uint64_t value) {
  for (unsigned i = 0; i < 8; ++i) {
    p[i] = static_cast<uint8_t>(value >> (8u * i));
  }
}

bool startsWithMagic(const uint8_t* data, size_t available) {
  if (available < kMagic.size()) {
    return false;
  }
  return std::equal(kMagic.begin(), kMagic.end(), data);
}

size_t findMagic(const uint8_t* data, size_t begin, size_t end) {
  if (end < kMagic.size() || begin > end - kMagic.size()) {
    return end;
  }
  for (size_t i = begin; i + kMagic.size() <= end; ++i) {
    if (data[i] == kMagic[0] && std::equal(kMagic.begin(), kMagic.end(), data + i)) {
      return i;
    }
  }
  return end;
}

}

const char* frameTypeName(FrameType value) {
  switch (value) {
    case FrameType::Metadata:
      return "METADATA";
    case FrameType::PathChunk:
      return "PATH_CHUNK";
  }
  return "UNKNOWN";
}

const char* recordStateName(RecordState value) {
  switch (value) {
    case RecordState::Complete:
      return "COMPLETE";
    case RecordState::Incomplete:
      return "INCOMPLETE";
    case RecordState::Truncated:
      return "TRUNCATED";
    case RecordState::MissingMetadata:
      return "MISSING_METADATA";
    case RecordState::EmptyOperation:
      return "EMPTY_OPERATION";
    case RecordState::SinglePointSubpath:
      return "SINGLE_POINT_SUBPATH";
    case RecordState::DeclaredPointMismatch:
      return "DECLARED_POINT_MISMATCH";
    case RecordState::InvalidPath:
      return "INVALID_PATH";
    case RecordState::DuplicateConflict:
      return "DUPLICATE_CONFLICT";
  }
  return "INVALID_PATH";
}

const char* conclusionName(Conclusion value) {
  switch (value) {
    case Conclusion::Presentable:
      return "PRESENTABLE";
    case Conclusion::NeedsReview:
      return "NEEDS_REVIEW";
    case Conclusion::ReturnToStation:
      return "RETURN_TO_STATION";
  }
  return "RETURN_TO_STATION";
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

std::array<uint8_t, kFrameHeaderBytes> encodeFrameHeader(
    FrameType type, uint8_t flags, uint64_t record_id, uint32_t payload_size,
    uint32_t a, uint32_t b, uint32_t payload_crc) {
  std::array<uint8_t, kFrameHeaderBytes> header{};
  std::copy(kMagic.begin(), kMagic.end(), header.begin());
  header[4] = static_cast<uint8_t>(kWireVersion);
  header[5] = static_cast<uint8_t>(type);
  header[6] = flags;
  header[7] = static_cast<uint8_t>(kFrameHeaderBytes);
  writeLe64(header.data() + 8, record_id);
  writeLe32(header.data() + 16, payload_size);
  writeLe32(header.data() + 20, a);
  writeLe32(header.data() + 24, b);
  writeLe32(header.data() + 28, 0);
  writeLe32(header.data() + 32, payload_crc);
  const uint32_t header_crc = crc32(header.data(), 36);
  writeLe32(header.data() + 36, header_crc);
  return header;
}

FrameParser::FrameParser(FrameHandler on_frame, ErrorHandler on_error)
    : on_frame_(std::move(on_frame)), on_error_(std::move(on_error)) {
  buffer_.reserve(2u * 1024u * 1024u);
}

void FrameParser::report(FrameError error) {
  if (on_error_) {
    on_error_(error);
  }
}

bool FrameParser::parseHeader(const uint8_t* data, uint64_t stream_offset,
                              uint32_t& total_size, Frame& frame,
                              FrameError& error) const {
  const uint64_t offset = stream_offset;
  if (data[4] != kWireVersion) {
    error = FrameError{"UNSUPPORTED_VERSION", "frame version is not 1", offset,
                       0, false, false};
    return false;
  }
  if (data[7] != kFrameHeaderBytes) {
    error = FrameError{"INVALID_HEADER", "header_size is not 40", offset, 0,
                       false, false};
    return false;
  }
  const uint8_t type_byte = data[5];
  if (type_byte != static_cast<uint8_t>(FrameType::Metadata) &&
      type_byte != static_cast<uint8_t>(FrameType::PathChunk)) {
    error = FrameError{"INVALID_HEADER", "unknown frame type", offset, 0, false,
                       false};
    return false;
  }
  const uint32_t expected_header_crc = readLe32(data + 36);
  if (crc32(data, 36) != expected_header_crc) {
    const uint64_t record_id = readLe64(data + 8);
    error = FrameError{"HEADER_CRC_MISMATCH", "frame header CRC32 mismatch",
                       offset, record_id, true, false};
    return false;
  }
  const uint32_t payload_size = readLe32(data + 16);
  if (payload_size > kMaxFramePayload) {
    const uint64_t record_id = readLe64(data + 8);
    error = FrameError{"PAYLOAD_TOO_LARGE",
                       "payload exceeds 8 MiB frame limit", offset, record_id,
                       true, false};
    return false;
  }
  total_size = static_cast<uint32_t>(kFrameHeaderBytes + payload_size);
  frame.type = static_cast<FrameType>(type_byte);
  frame.flags = data[6];
  frame.record_id = readLe64(data + 8);
  frame.payload_size = payload_size;
  frame.a = readLe32(data + 20);
  frame.b = readLe32(data + 24);
  frame.stream_offset = offset;
  frame.payload_offset = offset + kFrameHeaderBytes;
  return true;
}

void FrameParser::feed(const uint8_t* data, size_t size) {
  if (finished_) {
    return;
  }
  buffer_.insert(buffer_.end(), data, data + size);

  while (head_ < buffer_.size()) {
    const size_t available = buffer_.size() - head_;
    const uint8_t* current = buffer_.data() + head_;

    if (available < 4) {
      const size_t compare = std::min(available, kMagic.size());
      if (!std::equal(current, current + compare, kMagic.begin())) {
        FrameError error{"INVALID_MAGIC", "bytes do not start with GSB1",
                         buffer_base_ + head_, 0, false, false};
        report(std::move(error));
        ++head_;
        continue;
      }
      break;
    }

    if (!startsWithMagic(current, available)) {
      const size_t next = findMagic(buffer_.data(), head_ + 1, buffer_.size());
      const size_t garbage_end = next == buffer_.size() ? buffer_.size() : next;
      const size_t garbage = garbage_end - head_;
      FrameError error{"INVALID_MAGIC", "skipped " + std::to_string(garbage) +
                                             " byte(s) without GSB1 magic",
                       buffer_base_ + head_, 0, false, false};
      report(std::move(error));
      head_ = next;
      if (head_ == buffer_.size()) {
        break;
      }
      continue;
    }

    if (available < kFrameHeaderBytes) {
      break;
    }

    Frame frame;
    FrameError error;
    uint32_t total_size = 0;
    if (!parseHeader(current, buffer_base_ + head_, total_size, frame, error)) {
      report(std::move(error));
      ++head_;
      continue;
    }

    if (available < total_size) {
      break;
    }

    const uint32_t expected_payload_crc = readLe32(current + 32);
    const uint8_t* payload = current + kFrameHeaderBytes;
    if (crc32(payload, frame.payload_size) != expected_payload_crc) {
      FrameError payload_error{"PAYLOAD_CRC_MISMATCH",
                               "frame payload CRC32 mismatch",
                               buffer_base_ + head_, frame.record_id, true,
                               false};
      report(std::move(payload_error));
      head_ += total_size;
      continue;
    }

    frame.payload.assign(payload, payload + frame.payload_size);
    ++frame_count_;
    head_ += total_size;
    if (on_frame_) {
      on_frame_(std::move(frame));
    }
  }

  compact();
}

void FrameParser::finish() {
  if (finished_) {
    return;
  }
  finished_ = true;
  if (head_ < buffer_.size()) {
    const size_t available = buffer_.size() - head_;
    const uint8_t* current = buffer_.data() + head_;
    FrameError error;
    error.category = "TRAILING_TRUNCATED_FRAME";
    error.detail = "stream ended with a partial frame";
    error.stream_offset = buffer_base_ + head_;
    error.trailing = true;
    if (available >= 16 && startsWithMagic(current, available)) {
      error.record_id = readLe64(current + 8);
      error.has_record_id = true;
      if (available >= kFrameHeaderBytes) {
        error.detail += " (complete header, truncated payload)";
      } else {
        error.detail += " (truncated header)";
      }
    }
    report(std::move(error));
  }
  buffer_.clear();
  buffer_.shrink_to_fit();
  head_ = 0;
}

void FrameParser::compact() {
  if (head_ == 0) {
    return;
  }
  if (head_ == buffer_.size()) {
    buffer_base_ += head_;
    buffer_.clear();
    head_ = 0;
    return;
  }
  if (head_ >= 1024u * 1024u || head_ * 2u >= buffer_.size()) {
    buffer_base_ += head_;
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<ptrdiff_t>(head_));
    head_ = 0;
  }
}

}
