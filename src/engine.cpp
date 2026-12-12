#include "strain_screen/engine.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace strain_screen {
namespace {

struct Span {
    std::int64_t start = 0;
    std::int64_t end = 0;
};

class SpanUnion {
public:
    SpanUnion() = default;

    explicit SpanUnion(std::vector<Span> spans) : spans_(std::move(spans)) {
        build();
    }

    void build() {
        std::sort(spans_.begin(), spans_.end(), [](const Span& a, const Span& b) {
            return a.start < b.start || (a.start == b.start && a.end < b.end);
        });

        std::vector<Span> merged;
        merged.reserve(spans_.size());
        for (const Span& span : spans_) {
            if (merged.empty() || span.start > merged.back().end) {
                merged.push_back(span);
            } else if (span.end > merged.back().end) {
                merged.back().end = span.end;
            }
        }
        spans_.swap(merged);
        ends_.clear();
        ends_.reserve(spans_.size());
        for (const Span& span : spans_) {
            ends_.push_back(span.end);
        }
    }

    bool empty() const noexcept { return spans_.empty(); }

    bool overlaps(std::int64_t start, std::int64_t end) const noexcept {
        if (spans_.empty()) {
            return false;
        }
        const auto it = std::lower_bound(ends_.begin(), ends_.end(), start);
        if (it == ends_.end()) {
            return false;
        }
        const std::size_t index = static_cast<std::size_t>(it - ends_.begin());
        return spans_[index].start <= end;
    }

private:
    std::vector<Span> spans_;
    std::vector<std::int64_t> ends_;
};

struct TargetEntry {
    std::int64_t start = 0;
    std::int64_t end = 0;
    char strand = '.';
    std::string id;
};

struct PreparedTargetSet {
    std::string medium;
    std::string condition_version;
    std::string target_version;
    std::vector<TargetEntry> targets;

    // For checking whether a strain interval hits any target.
    SpanUnion targets_for_query_plus;
    SpanUnion targets_for_query_minus;
    SpanUnion targets_for_query_unknown;
};

char normalize_strand(char strand) {
    if (strand == '+' || strand == '-') {
        return strand;
    }
    return '.';
}

void add_span(std::vector<Span>& spans, const Interval& interval) {
    spans.push_back(Span{interval.start, interval.end});
}

std::vector<Interval> sorted_unique_intervals(const std::vector<Interval>& input) {
    std::vector<Interval> copy = input;
    std::sort(copy.begin(), copy.end(), [](const Interval& a, const Interval& b) {
        if (a.start != b.start) {
            return a.start < b.start;
        }
        if (a.end != b.end) {
            return a.end < b.end;
        }
        return a.strand < b.strand;
    });
    copy.erase(std::unique(copy.begin(), copy.end(), [](const Interval& a, const Interval& b) {
        return a.start == b.start && a.end == b.end && a.strand == b.strand;
    }), copy.end());
    return copy;
}

void sort_unique_strings(std::vector<std::string>* values) {
    std::sort(values->begin(), values->end());
    values->erase(std::unique(values->begin(), values->end()), values->end());
}

const SpanUnion& target_union_for_query(const PreparedTargetSet& target_set,
                                        char query_strand,
                                        StrandPolicy policy) {
    if (policy == StrandPolicy::kAny || normalize_strand(query_strand) == '.') {
        return target_set.targets_for_query_unknown;
    }
    if (policy == StrandPolicy::kSame) {
        return query_strand == '+' ? target_set.targets_for_query_plus
                                   : target_set.targets_for_query_minus;
    }
    return query_strand == '+' ? target_set.targets_for_query_minus
                               : target_set.targets_for_query_plus;
}

const SpanUnion& select_query_union(const SpanUnion& query_all,
                                    const SpanUnion& query_plus,
                                    const SpanUnion& query_minus,
                                    char target_strand,
                                    StrandPolicy policy) {
    if (policy == StrandPolicy::kAny || normalize_strand(target_strand) == '.') {
        return query_all;
    }
    if (policy == StrandPolicy::kSame) {
        return target_strand == '+' ? query_plus : query_minus;
    }
    return target_strand == '+' ? query_minus : query_plus;
}

StrainStatus classify_status(const std::vector<Interval>& intervals,
                             std::size_t unique_count) {
    if (intervals.empty()) {
        return StrainStatus::kEmptyIntervals;
    }
    if (intervals.size() == 1) {
        return StrainStatus::kSingleInterval;
    }
    if (unique_count < intervals.size()) {
        if (unique_count == 1) {
            return StrainStatus::kAllDuplicateIntervals;
        }
        return StrainStatus::kDuplicateIntervals;
    }
    return StrainStatus::kNormal;
}

}  // namespace

const char* to_string(StrandPolicy policy) {
    switch (policy) {
        case StrandPolicy::kAny:
            return "any";
        case StrandPolicy::kSame:
            return "same";
        case StrandPolicy::kOpposite:
            return "opposite";
    }
    return "any";
}

const char* to_string(CardinalitySide side) {
    switch (side) {
        case CardinalitySide::kTarget:
            return "target";
        case CardinalitySide::kStrain:
            return "strain";
    }
    return "target";
}

const char* to_string(StrainStatus status) {
    switch (status) {
        case StrainStatus::kNormal:
            return "normal";
        case StrainStatus::kEmptyIntervals:
            return "empty_intervals";
        case StrainStatus::kSingleInterval:
            return "single_interval";
        case StrainStatus::kAllDuplicateIntervals:
            return "all_duplicate_intervals";
        case StrainStatus::kDuplicateIntervals:
            return "duplicate_intervals";
    }
    return "normal";
}

bool parse_strand_policy(const std::string& text, StrandPolicy* out) {
    std::string lowered;
    lowered.reserve(text.size());
    for (char ch : text) {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (lowered == "any" || lowered == "ignore" || lowered == "none") {
        if (out != nullptr) {
            *out = StrandPolicy::kAny;
        }
        return true;
    }
    if (lowered == "same" || lowered == "match") {
        if (out != nullptr) {
            *out = StrandPolicy::kSame;
        }
        return true;
    }
    if (lowered == "opposite" || lowered == "opp") {
        if (out != nullptr) {
            *out = StrandPolicy::kOpposite;
        }
        return true;
    }
    return false;
}

bool parse_cardinality_side(const std::string& text, CardinalitySide* out) {
    std::string lowered;
    lowered.reserve(text.size());
    for (char ch : text) {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (lowered == "target" || lowered == "targets" || lowered == "target_interval") {
        if (out != nullptr) {
            *out = CardinalitySide::kTarget;
        }
        return true;
    }
    if (lowered == "strain" || lowered == "query" || lowered == "strain_interval") {
        if (out != nullptr) {
            *out = CardinalitySide::kStrain;
        }
        return true;
    }
    return false;
}

struct ScreeningEngine::Impl {
    std::vector<PreparedTargetSet> prepared;
    std::unordered_map<std::string, std::size_t> by_medium;
};

ScreeningEngine::ScreeningEngine(std::vector<TargetSet> target_sets,
                                 ScreenOptions options)
    : target_sets_(std::move(target_sets)), options_(options), impl_(std::make_unique<Impl>()) {
    impl_->prepared.reserve(target_sets_.size());
    for (TargetSet& source : target_sets_) {
        PreparedTargetSet prepared;
        prepared.medium = source.medium;
        prepared.condition_version = source.condition_version;
        prepared.target_version = source.target_version;
        prepared.targets.reserve(source.intervals.size());

        std::vector<Span> all_targets;
        std::vector<Span> plus_targets;
        std::vector<Span> minus_targets;
        for (const Interval& interval : source.intervals) {
            if (interval.start > interval.end) {
                throw std::invalid_argument("target interval start is greater than end: " + interval.id);
            }
            const char strand = normalize_strand(interval.strand);
            TargetEntry entry;
            entry.start = interval.start;
            entry.end = interval.end;
            entry.strand = strand;
            entry.id = interval.id;
            prepared.targets.push_back(std::move(entry));

            all_targets.push_back(Span{interval.start, interval.end});
            if (strand != '-') {
                plus_targets.push_back(Span{interval.start, interval.end});
            }
            if (strand != '+') {
                minus_targets.push_back(Span{interval.start, interval.end});
            }
        }

        prepared.targets_for_query_unknown = SpanUnion(std::move(all_targets));
        prepared.targets_for_query_plus = SpanUnion(plus_targets);
        prepared.targets_for_query_minus = SpanUnion(std::move(minus_targets));

        if (!impl_->by_medium.emplace(prepared.medium, impl_->prepared.size()).second) {
            throw std::invalid_argument("duplicate target-set medium: " + prepared.medium);
        }
        impl_->prepared.push_back(std::move(prepared));
    }
}

ScreeningEngine::~ScreeningEngine() = default;

ScreeningEngine::ScreeningEngine(ScreeningEngine&&) noexcept = default;

ScreeningEngine& ScreeningEngine::operator=(ScreeningEngine&&) noexcept = default;

StrainResult ScreeningEngine::screen(const Strain& strain) const {
    StrainResult result;
    result.strain_id = strain.id;
    result.medium = strain.medium;
    result.registered_interval_count = static_cast<std::uint32_t>(strain.intervals.size());

    for (const Interval& interval : strain.intervals) {
        if (interval.start > interval.end) {
            throw std::invalid_argument("strain interval start is greater than end: " +
                                        strain.id + "/" + interval.id);
        }
    }

    const std::vector<Interval> unique_intervals = sorted_unique_intervals(strain.intervals);
    result.unique_interval_count = static_cast<std::uint32_t>(unique_intervals.size());
    result.status = classify_status(strain.intervals, unique_intervals.size());

    std::string medium = strain.medium;
    if (medium.empty() && impl_->prepared.size() == 1) {
        medium = impl_->prepared.front().medium;
    }
    result.medium = medium;
    const auto it = impl_->by_medium.find(medium);
    if (it == impl_->by_medium.end()) {
        result.intersection_cardinality = 0;
        return result;
    }

    const PreparedTargetSet& target_set = impl_->prepared[it->second];
    result.target_condition_found = true;
    result.condition_version = target_set.condition_version;
    result.target_version = target_set.target_version;

    if (unique_intervals.empty() || target_set.targets.empty()) {
        return result;
    }

    std::vector<Span> query_all;
    std::vector<Span> query_plus;
    std::vector<Span> query_minus;
    query_all.reserve(unique_intervals.size());
    query_plus.reserve(unique_intervals.size());
    query_minus.reserve(unique_intervals.size());
    for (const Interval& interval : unique_intervals) {
        add_span(query_all, interval);
        if (interval.strand != '-') {
            add_span(query_plus, interval);
        }
        if (interval.strand != '+') {
            add_span(query_minus, interval);
        }
    }

    const SpanUnion query_union_all(std::move(query_all));
    const SpanUnion query_union_plus(std::move(query_plus));
    const SpanUnion query_union_minus(std::move(query_minus));

    std::vector<std::string> candidate_targets;
    candidate_targets.reserve(target_set.targets.size());
    for (const TargetEntry& target : target_set.targets) {
        const SpanUnion& query_union = select_query_union(
            query_union_all, query_union_plus, query_union_minus,
            target.strand, options_.strand_policy);
        if (query_union.overlaps(target.start, target.end)) {
            candidate_targets.push_back(target.id);
        }
    }

    std::vector<std::string> candidate_intervals;
    candidate_intervals.reserve(strain.intervals.size());
    for (const Interval& interval : strain.intervals) {
        const SpanUnion& target_union =
            target_union_for_query(target_set, interval.strand, options_.strand_policy);
        if (target_union.overlaps(interval.start, interval.end)) {
            candidate_intervals.push_back(interval.id);
        }
    }

    sort_unique_strings(&candidate_targets);
    sort_unique_strings(&candidate_intervals);
    result.target_candidate_count = static_cast<std::uint32_t>(candidate_targets.size());
    result.interval_candidate_count = static_cast<std::uint32_t>(candidate_intervals.size());
    result.candidate_target_ids = std::move(candidate_targets);
    result.candidate_interval_ids = std::move(candidate_intervals);
    result.intersection_cardinality = options_.cardinality_side == CardinalitySide::kTarget
                                          ? result.target_candidate_count
                                          : result.interval_candidate_count;
    return result;
}

std::vector<StrainResult> ScreeningEngine::screen_batch(
    const std::vector<Strain>& strains) const {
    std::unordered_set<std::string> seen_ids;
    seen_ids.reserve(strains.size() * 2 + 1);
    std::vector<StrainResult> results;
    results.reserve(strains.size());
    for (const Strain& strain : strains) {
        if (!seen_ids.insert(strain.id).second) {
            throw std::invalid_argument("duplicate strain id in batch: " + strain.id);
        }
        results.push_back(screen(strain));
    }

    std::sort(results.begin(), results.end(), [this](const StrainResult& a,
                                                     const StrainResult& b) {
        if (a.intersection_cardinality != b.intersection_cardinality) {
            return a.intersection_cardinality > b.intersection_cardinality;
        }
        return a.strain_id < b.strain_id;
    });
    return results;
}

}  // namespace strain_screen
