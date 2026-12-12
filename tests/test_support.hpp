#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "stageflow/rectifier.hpp"
#include "stageflow/wire.hpp"

namespace test_support {

struct PacketSpec {
  uint64_t stage_id = 0;
  uint16_t seq = 0;
  uint16_t count = 0;
  uint64_t capture_ns = 0;
  std::string payload;
};

inline void put16(std::vector<uint8_t>* out, uint16_t value) {
  out->push_back(static_cast<uint8_t>(value));
  out->push_back(static_cast<uint8_t>(value >> 8u));
}

inline void put32(std::vector<uint8_t>* out, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) {
    out->push_back(static_cast<uint8_t>(value >> (8u * i)));
  }
}

inline void put64(std::vector<uint8_t>* out, uint64_t value) {
  for (unsigned i = 0; i < 8; ++i) {
    out->push_back(static_cast<uint8_t>(value >> (8u * i)));
  }
}

inline std::vector<uint8_t> packetBytes(const PacketSpec& spec,
                                        bool corrupt_crc = false) {
  std::vector<uint8_t> out;
  out.insert(out.end(), {'S', 'F', 'T', '1'});
  out.push_back(1);
  out.push_back(0);
  put16(&out, stageflow::kHeaderBytes);
  put32(&out, static_cast<uint32_t>(stageflow::kHeaderBytes +
                                    spec.payload.size()));
  put64(&out, spec.stage_id);
  put16(&out, spec.seq);
  put16(&out, spec.count);
  put64(&out, spec.capture_ns);
  put32(&out, static_cast<uint32_t>(spec.payload.size()));
  uint32_t crc = stageflow::crc32(
      reinterpret_cast<const uint8_t*>(spec.payload.data()),
      spec.payload.size());
  if (corrupt_crc) {
    crc ^= 0xFFFFFFFFu;
  }
  put32(&out, crc);
  put64(&out, 0);
  out.insert(out.end(), spec.payload.begin(), spec.payload.end());
  return out;
}

inline std::vector<uint8_t> concatPackets(
    const std::vector<PacketSpec>& packets) {
  std::vector<uint8_t> stream;
  for (const PacketSpec& packet : packets) {
    const auto bytes = packetBytes(packet);
    stream.insert(stream.end(), bytes.begin(), bytes.end());
  }
  return stream;
}

inline void feedChunked(stageflow::Rectifier* rectifier,
                        const std::vector<uint8_t>& stream, size_t chunk) {
  for (size_t offset = 0; offset < stream.size(); offset += chunk) {
    rectifier->feed(stream.data() + offset,
                    std::min(chunk, stream.size() - offset));
  }
  rectifier->finish();
}

inline const stageflow::StageRecord* findRecord(
    const stageflow::Rectifier& rectifier, uint64_t stage_id) {
  for (const stageflow::StageRecord* record : rectifier.orderedRecords()) {
    if (record->stage_id == stage_id) {
      return record;
    }
  }
  return nullptr;
}

}  // namespace test_support

