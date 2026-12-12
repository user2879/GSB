#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace astro {

enum class TargetStatus {
    Unknown,
    Active,
    Revoked,
    PendingCorrection,
    Truncated
};

enum class QualityClass {
    Ok,
    EmptyField,
    SingleField,
    TruncatedTarget
};

struct FieldValue {
    std::string key;
    std::string text;
    std::uint64_t line_offset = 0;
    std::uint64_t value_offset = 0;
};

struct Notice {
    std::string format = "ASTRO";
    std::string version = "1";
    std::string doc_id;
    std::string kind;  // CAND, REV, CANC, CONF
    std::string target_id;
    std::uint64_t revision = 0;
    std::string category;  // Candidate category, or revocation reason for CANC
    std::string issued_at;
    std::vector<FieldValue> fields;
    std::uint64_t start_offset = 0;
    std::uint64_t end_offset = 0;
};

struct Finding {
    std::string category;
    std::string target_id;
    std::string detail;
    std::uint64_t offset = 0;
    std::uint64_t field_offset = 0;
};

struct LatencySample {
    std::string target_id;
    std::string doc_id;
    std::string reason;
    std::uint64_t end_offset = 0;
    std::uint64_t revision = 0;
    std::int64_t latency_ns = 0;
};

struct TargetView {
    std::string target_id;
    std::string declared_category;
    std::string summary_category;
    std::uint64_t revision = 0;
    std::uint64_t last_effective_revision = 0;
    TargetStatus status = TargetStatus::Unknown;
    QualityClass quality = QualityClass::Ok;
    bool known = false;
    bool valid = false;
    bool dispatchable = false;
    std::string revoke_reason;
    std::vector<FieldValue> fields;
    std::uint64_t first_offset = 0;
    std::uint64_t last_offset = 0;
    std::uint64_t pending_since_offset = 0;
};

struct Summary {
    std::unordered_map<std::string, std::uint64_t> categories;
    std::uint64_t dispatchable = 0;
    std::uint64_t active = 0;
    std::uint64_t revoked = 0;
    std::uint64_t pending_correction = 0;
    std::uint64_t truncated = 0;
    std::uint64_t unknown_category = 0;
};

struct LatencyReport {
    std::uint64_t count = 0;
    std::int64_t min_ns = 0;
    std::int64_t p50_ns = 0;
    std::int64_t p95_ns = 0;
    std::int64_t p99_ns = 0;
    std::int64_t max_ns = 0;
};

const char* statusName(TargetStatus status);
const char* qualityName(QualityClass quality);

class Rectifier {
public:
    explicit Rectifier(std::vector<std::string> known_categories = {});

    // Applies one completely parsed notification. arrival_ns is the timestamp
    // immediately before settlement of the record's terminating byte. The
    // returned sample is populated only when a dispatchable target exits.
    const LatencySample* apply(const Notice& notice, std::int64_t arrival_ns);

    // Records a block that never reached its terminator (EOF or resynchronization).
    void recordTruncated(const std::string& target_id,
                         std::uint64_t start_offset,
                         std::uint64_t tail_offset,
                         const std::vector<FieldValue>& partial_fields);

    TargetView lookup(std::string_view target_id) const;
    bool known(std::string_view target_id) const;

    const std::vector<std::string>& order() const { return order_; }
    std::vector<TargetView> targets() const;
    Summary summary() const;
    const std::vector<Finding>& findings() const { return findings_; }
    void addFinding(Finding finding) { findings_.push_back(std::move(finding)); }
    const std::vector<LatencySample>& latencies() const { return latencies_; }
    LatencyReport latencyReport() const;
    std::uint64_t notice_count() const { return notice_count_; }

    std::string categoryFor(const std::string& declared) const;

private:
    struct State {
        TargetView view;
        std::uint64_t field_revision = 0;
        std::uint64_t cancel_revision = 0;
        bool has_field_snapshot = false;
        bool early_pending = false;
    };

    State& ensureState(const std::string& id, std::uint64_t offset);
    void classifyQuality(State& state, const Notice& notice);
    void addQualityFindings(const Notice& notice);
    void applyFieldSnapshot(State& state, const Notice& notice);
    void promoteToActive(State& state, const Notice& notice);

    std::vector<std::string> known_categories_;
    std::unordered_map<std::string, State> states_;
    std::vector<std::string> order_;
    std::vector<Finding> findings_;
    std::vector<LatencySample> latencies_;
    std::uint64_t notice_count_ = 0;
};

}  // namespace astro
