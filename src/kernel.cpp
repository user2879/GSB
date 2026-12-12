#include "gsb/kernel.h"

#include <algorithm>
#include <limits>

namespace gsb {

AbortPlan::AbortPlan(std::uint32_t channel_count, std::vector<bool> channel_present)
    : channel_count_(channel_count), channel_present_(std::move(channel_present)),
      cuts_(std::max<std::uint32_t>(channel_count, 1)) {
    if (channel_present_.size() < channel_count_) {
        channel_present_.resize(channel_count_, false);
    }
}

void AbortPlan::add(Notice notice) { notices_.push_back(std::move(notice)); }

std::vector<NoticeResolution> AbortPlan::resolve(const RecordProbe& probe,
                                                 const TagLookup& tag_lookup) {
    std::vector<NoticeResolution> resolutions(notices_.size());
    for (std::size_t i = 0; i < notices_.size(); ++i) {
        resolutions[i].announce_seq = notices_[i].announce_seq;
        resolutions[i].channel = notices_[i].channel;
        resolutions[i].has_target_tag = notices_[i].target_tag.has_value();
        if (notices_[i].target_tag) {
            resolutions[i].target_tag = *notices_[i].target_tag;
        }
        if (notices_[i].target_order) {
            resolutions[i].target_order = *notices_[i].target_order;
        }
        if (notices_[i].truncate_pos) {
            resolutions[i].truncate_pos = *notices_[i].truncate_pos;
        }
    }

    std::vector<std::size_t> order(notices_.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t lhs, std::size_t rhs) {
        if (notices_[lhs].announce_seq != notices_[rhs].announce_seq) {
            return notices_[lhs].announce_seq < notices_[rhs].announce_seq;
        }
        return notices_[lhs].source_index < notices_[rhs].source_index;
    });

    for (std::size_t original_index : order) {
        const Notice& notice = notices_[original_index];
        NoticeResolution& resolution = resolutions[original_index];

        if (notice.channel >= channel_count_ ||
            (notice.channel < channel_present_.size() && !channel_present_[notice.channel])) {
            resolution.code = NoticeCode::UnknownChannel;
            continue;
        }

        std::optional<std::uint64_t> target_order = notice.target_order;
        if (!target_order && notice.target_tag) {
            std::uint64_t looked_up = 0;
            if (tag_lookup && tag_lookup(*notice.target_tag, looked_up)) {
                target_order = looked_up;
            }
        }
        if (!target_order) {
            resolution.code = NoticeCode::MissingTarget;
            continue;
        }
        resolution.target_order = *target_order;

        RecordMeta meta;
        if (*target_order == 0 || !probe || !probe(*target_order, meta)) {
            resolution.code = NoticeCode::TargetNotFound;
            continue;
        }
        resolution.target_payload_bytes = meta.payload_bytes;
        if (meta.channel != notice.channel) {
            resolution.code = NoticeCode::TargetOrderOnOtherChannel;
            continue;
        }

        if (!notice.truncate_pos) {
            resolution.code = NoticeCode::TruncatePositionMissing;
            continue;
        }
        if (*notice.truncate_pos > meta.payload_bytes ||
            *notice.truncate_pos == std::numeric_limits<std::uint32_t>::max()) {
            resolution.code = NoticeCode::TruncatePositionOutOfRange;
            continue;
        }

        CutPoint& cut = cuts_[notice.channel];
        if (cut.active) {
            resolution.code = NoticeCode::Superseded;
            continue;
        }

        cut.active = true;
        cut.target_order = *target_order;
        cut.truncate_pos = *notice.truncate_pos;
        cut.announce_seq = notice.announce_seq;
        resolution.code = NoticeCode::Applied;
    }

    return resolutions;
}

const CutPoint& AbortPlan::cut(std::uint16_t channel) const {
    static const CutPoint inactive{};
    if (channel >= cuts_.size()) {
        return inactive;
    }
    return cuts_[channel];
}

FinalStatus AbortPlan::status_at(std::uint16_t channel, std::uint64_t order,
                                 std::uint32_t* truncate_pos) const {
    return decide_status(cut(channel), order, truncate_pos);
}

FinalStatus decide_status(const CutPoint& cut, std::uint64_t order,
                          std::uint32_t* truncate_pos) {
    if (cut.active) {
        if (order < cut.target_order) {
            if (truncate_pos) {
                *truncate_pos = kNoTruncation;
            }
            return FinalStatus::Completed;
        }
        if (order == cut.target_order) {
            if (truncate_pos) {
                *truncate_pos = cut.truncate_pos;
            }
            return FinalStatus::Aborted;
        }
        if (truncate_pos) {
            *truncate_pos = kNoTruncation;
        }
        return FinalStatus::NotStarted;
    }
    if (truncate_pos) {
        *truncate_pos = kNoTruncation;
    }
    return FinalStatus::Completed;
}

}  // namespace gsb

