#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "stageflow/types.hpp"
#include "stageflow/wire.hpp"

namespace stageflow {

class Rectifier {
 public:
  Rectifier();

  void reserveInputBytes(size_t bytes);
  void feed(const uint8_t* data, size_t size);
  void feedByte(uint8_t byte) { framer_.feedByte(byte); }
  void finish();

  const std::vector<const StageRecord*>& orderedRecords() const {
    return ordered_records_;
  }
  const std::vector<Finding>& findings() const { return findings_; }

  StageQuery query(uint64_t stage_id) const;
  FieldValue materializeField(const StageRecord& record,
                              const FieldSpan& span) const;

  uint64_t ingestedBytes() const { return framer_.consumedBytes(); }
  uint64_t duplicateSegments() const { return duplicate_segments_; }
  uint64_t stageCount() const { return stages_.size(); }

  size_t arenaBytes() const { return arena_.size(); }
  size_t overlapCount() const;

 private:
  struct StageState {
    explicit StageState(uint64_t value) : stage_id(value) {}

    uint64_t stage_id = 0;
    bool has_segment_count = false;
    uint16_t segment_count = 0;
    std::array<SegmentRef, kMaxSegments> segments{};
    std::array<bool, kMaxSegments> present{};
    uint16_t received_segments = 0;
    uint64_t duplicate_segments = 0;
    bool conflicting_duplicate = false;
    bool finalized = false;
    std::unique_ptr<StageRecord> record;
  };

  void onPacket(const PacketView& packet);
  void onFrameError(const FrameError& error);
  void finalizeStage(StageState& state, bool emit_findings);
  StageRecord parseStage(const StageState& state, bool emit_findings,
                         std::vector<Finding>* findings) const;
  std::string copyLogicalRange(const StageRecord& record, uint64_t begin,
                               uint64_t end) const;
  std::string decodeLogicalRange(const StageRecord& record, uint64_t begin,
                                 uint64_t end) const;

  PacketFramer framer_;
  std::vector<char> arena_;
  std::unordered_map<uint64_t, StageState> stages_;
  std::vector<Finding> findings_;
  std::vector<const StageRecord*> ordered_records_;
  uint64_t duplicate_segments_ = 0;
  bool finished_ = false;
};

}  // namespace stageflow
