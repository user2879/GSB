#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace strain_screen {

enum class StrandPolicy {
    kAny,
    kSame,
    kOpposite,
};

enum class CardinalitySide {
    kTarget,
    kStrain,
};

enum class StrainStatus {
    kNormal,
    kEmptyIntervals,
    kSingleInterval,
    kAllDuplicateIntervals,
    kDuplicateIntervals,
};

const char* to_string(StrandPolicy policy);
const char* to_string(CardinalitySide side);
const char* to_string(StrainStatus status);

bool parse_strand_policy(const std::string& text, StrandPolicy* out);
bool parse_cardinality_side(const std::string& text, CardinalitySide* out);

struct Interval {
    std::int64_t start = 0;
    std::int64_t end = 0;
    char strand = '.';
    std::string id;
};

struct Strain {
    std::string id;
    std::string medium;
    std::vector<Interval> intervals;
    bool declared_interval_count_present = false;
    std::uint32_t declared_interval_count = 0;
};

struct TargetSet {
    std::string medium;
    std::string condition_version;
    std::string target_version;
    std::vector<Interval> intervals;
};

struct ScreenOptions {
    StrandPolicy strand_policy = StrandPolicy::kAny;
    CardinalitySide cardinality_side = CardinalitySide::kTarget;
};

struct StrainResult {
    std::string strain_id;
    std::string medium;
    std::string condition_version;
    std::string target_version;
    StrainStatus status = StrainStatus::kNormal;
    bool target_condition_found = false;
    std::uint32_t registered_interval_count = 0;
    std::uint32_t unique_interval_count = 0;
    std::uint32_t target_candidate_count = 0;
    std::uint32_t interval_candidate_count = 0;
    std::uint32_t intersection_cardinality = 0;
    std::vector<std::string> candidate_target_ids;
    std::vector<std::string> candidate_interval_ids;
};

// The engine pre-processes target sets once and is immutable afterwards. One
// engine may be reused for several batches without retaining per-strain state.
class ScreeningEngine {
public:
    explicit ScreeningEngine(std::vector<TargetSet> target_sets,
                             ScreenOptions options = {});
    ~ScreeningEngine();

    ScreeningEngine(const ScreeningEngine&) = delete;
    ScreeningEngine& operator=(const ScreeningEngine&) = delete;
    ScreeningEngine(ScreeningEngine&&) noexcept;
    ScreeningEngine& operator=(ScreeningEngine&&) noexcept;

    const ScreenOptions& options() const noexcept { return options_; }

    StrainResult screen(const Strain& strain) const;

    // Results are ordered by intersection cardinality descending and strain id
    // ascending. Duplicate strain ids are rejected.
    std::vector<StrainResult> screen_batch(const std::vector<Strain>& strains) const;

    std::size_t target_set_count() const noexcept { return target_sets_.size(); }

private:
    struct Impl;
    std::vector<TargetSet> target_sets_;
    ScreenOptions options_;
    std::unique_ptr<Impl> impl_;
};

}  // namespace strain_screen
