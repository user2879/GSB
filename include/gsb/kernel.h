#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace gsb {

constexpr std::uint32_t kNoTruncation = 0xffffffffu;

enum class FinalStatus : std::uint8_t {
    Completed = 0,
    Aborted = 1,
    NotStarted = 2,
};

enum class NoticeCode : std::uint8_t {
    Applied = 0,
    UnknownChannel = 1,
    TargetNotFound = 2,
    TargetOrderOnOtherChannel = 3,
    TruncatePositionMissing = 4,
    TruncatePositionOutOfRange = 5,
    Superseded = 6,
    MissingTarget = 7,
};

struct RecordMeta {
    std::uint16_t channel = 0;
    std::uint16_t timeout = 0;
    std::uint32_t payload_bytes = 0;
};

struct Notice {
    std::uint64_t announce_seq = 0;
    std::uint16_t channel = 0;
    std::optional<std::uint64_t> target_order;
    std::optional<std::uint64_t> target_tag;
    std::optional<std::uint32_t> truncate_pos;
    std::uint64_t source_index = 0;
};

struct NoticeResolution {
    NoticeCode code = NoticeCode::TargetNotFound;
    std::uint64_t announce_seq = 0;
    std::uint16_t channel = 0;
    std::uint64_t target_order = 0;
    std::uint64_t target_tag = 0;
    bool has_target_tag = false;
    std::uint32_t truncate_pos = kNoTruncation;
    std::uint32_t target_payload_bytes = 0;
};

struct CutPoint {
    bool active = false;
    std::uint64_t target_order = 0;
    std::uint32_t truncate_pos = kNoTruncation;
    std::uint64_t announce_seq = 0;
};

inline const char* status_name(FinalStatus status) {
    switch (status) {
    case FinalStatus::Completed:
        return "completed";
    case FinalStatus::Aborted:
        return "aborted";
    case FinalStatus::NotStarted:
        return "not_started";
    }
    return "unknown";
}

inline const char* notice_code_name(NoticeCode code) {
    switch (code) {
    case NoticeCode::Applied:
        return "APPLIED";
    case NoticeCode::UnknownChannel:
        return "UNKNOWN_CHANNEL";
    case NoticeCode::TargetNotFound:
        return "TARGET_NOT_FOUND";
    case NoticeCode::TargetOrderOnOtherChannel:
        return "TARGET_ORDER_ON_OTHER_CHANNEL";
    case NoticeCode::TruncatePositionMissing:
        return "TRUNCATE_POSITION_MISSING";
    case NoticeCode::TruncatePositionOutOfRange:
        return "TRUNCATE_POSITION_OUT_OF_RANGE";
    case NoticeCode::Superseded:
        return "SUPERSEDED";
    case NoticeCode::MissingTarget:
        return "TARGET_MISSING";
    }
    return "UNKNOWN";
}

class AbortPlan {
public:
    using RecordProbe = std::function<bool(std::uint64_t order, RecordMeta& meta)>;
    using TagLookup = std::function<bool(std::uint64_t tag, std::uint64_t& order)>;

    AbortPlan(std::uint32_t channel_count, std::vector<bool> channel_present);

    void add(Notice notice);

    // Resolves every notice, classifies invalid notices, and selects the first
    // valid notice per channel by announce order. Results are returned in the
    // same order in which notices were added.
    std::vector<NoticeResolution> resolve(const RecordProbe& probe, const TagLookup& tag_lookup);

    const CutPoint& cut(std::uint16_t channel) const;
    FinalStatus status_at(std::uint16_t channel, std::uint64_t order,
                          std::uint32_t* truncate_pos = nullptr) const;
    std::uint32_t channel_count() const { return channel_count_; }

private:
    std::uint32_t channel_count_;
    std::vector<bool> channel_present_;
    std::vector<Notice> notices_;
    std::vector<CutPoint> cuts_;
};

// Small, allocation-free helper used by both tests and the file pipeline.
FinalStatus decide_status(const CutPoint& cut, std::uint64_t order,
                          std::uint32_t* truncate_pos = nullptr);

}  // namespace gsb

