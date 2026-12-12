#include "astro/rectifier.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace astro {

namespace {

std::int64_t steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

const char* statusName(TargetStatus status) {
    switch (status) {
        case TargetStatus::Unknown: return "UNKNOWN";
        case TargetStatus::Active: return "ACTIVE";
        case TargetStatus::Revoked: return "REVOKED";
        case TargetStatus::PendingCorrection: return "PENDING_CORRECTION";
        case TargetStatus::Truncated: return "TRUNCATED";
    }
    return "UNKNOWN";
}

const char* qualityName(QualityClass quality) {
    switch (quality) {
        case QualityClass::Ok: return "OK";
        case QualityClass::EmptyField: return "EMPTY_FIELD";
        case QualityClass::SingleField: return "SINGLE_FIELD";
        case QualityClass::TruncatedTarget: return "TRUNCATED_TARGET";
    }
    return "OK";
}

Rectifier::Rectifier(std::vector<std::string> known_categories)
    : known_categories_(std::move(known_categories)) {
    states_.reserve(8192);
    order_.reserve(4096);
    findings_.reserve(1024);
    latencies_.reserve(4096);
}

std::string Rectifier::categoryFor(const std::string& declared) const {
    if (declared.empty()) return "其他";
    if (known_categories_.empty()) return declared;
    for (const std::string& known : known_categories_) {
        if (known == declared) return declared;
    }
    return "其他";
}

Rectifier::State& Rectifier::ensureState(const std::string& id,
                                       std::uint64_t offset) {
    auto it = states_.find(id);
    if (it == states_.end()) {
        State state;
        state.view.target_id = id;
        state.view.known = true;
        state.view.first_offset = offset;
        state.view.status = TargetStatus::Unknown;
        auto [inserted, _] = states_.emplace(id, std::move(state));
        order_.push_back(id);
        return inserted->second;
    }
    if (it->second.view.first_offset == 0) {
        it->second.view.first_offset = offset;
    }
    return it->second;
}

void Rectifier::addQualityFindings(const Notice& notice) {
    // Control records carry their reason in the header pipe field and have
    // no attribute snapshot; empty/single-field and candidate-category
    // quality rules apply only to CAND/REV/CONF documents.
    if (notice.kind == "CANC") return;
    for (const FieldValue& field : notice.fields) {
        if (field.text.empty()) {
            findings_.push_back({
                "EMPTY_FIELD", notice.target_id,
                "declared field has an empty value: " + field.key,
                field.value_offset, field.line_offset});
        }
    }
    if (notice.fields.empty()) {
        findings_.push_back({
            "EMPTY_FIELD", notice.target_id,
            "candidate document contains no attribute fields",
            notice.start_offset, 0});
    } else if (notice.fields.size() == 1 && notice.fields.front().text.empty() == false) {
        findings_.push_back({
            "SINGLE_FIELD", notice.target_id,
            "candidate document contains exactly one field: " +
                notice.fields.front().key,
            notice.fields.front().line_offset,
            notice.fields.front().value_offset});
    }
    if (!notice.category.empty() &&
        categoryFor(notice.category) != notice.category) {
        findings_.push_back({
            "UNKNOWN_CATEGORY", notice.target_id,
            "declared category is not in the orchestration category list",
            notice.start_offset, 0});
    } else if (notice.category.empty() && notice.kind != "CANC") {
        findings_.push_back({
            "UNKNOWN_CATEGORY", notice.target_id,
            "candidate category is empty and is grouped as 其他",
            notice.start_offset, 0});
    }
}

void Rectifier::classifyQuality(State& state, const Notice& notice) {
    bool has_empty_value = false;
    for (const FieldValue& field : notice.fields) {
        if (field.text.empty()) has_empty_value = true;
    }
    if (has_empty_value || notice.fields.empty()) {
        state.view.quality = QualityClass::EmptyField;
    } else if (notice.fields.size() == 1) {
        state.view.quality = QualityClass::SingleField;
    } else {
        state.view.quality = QualityClass::Ok;
    }
}

void Rectifier::applyFieldSnapshot(State& state, const Notice& notice) {
    state.view.fields = notice.fields;
    state.view.declared_category = notice.category;
    state.view.summary_category = categoryFor(notice.category);
    state.view.revision = notice.revision;
    state.view.last_offset = notice.end_offset;
    state.field_revision = notice.revision;
    state.has_field_snapshot = true;
    classifyQuality(state, notice);
}

void Rectifier::promoteToActive(State& state, const Notice& notice) {
    applyFieldSnapshot(state, notice);
    state.view.status = TargetStatus::Active;
    state.view.valid = true;
    state.view.dispatchable = true;
    state.view.revoke_reason.clear();
    state.view.last_effective_revision = notice.revision;
    state.view.pending_since_offset = 0;
    state.early_pending = false;
}

const LatencySample* Rectifier::apply(const Notice& notice,
                                     std::int64_t arrival_ns) {
    ++notice_count_;
    addQualityFindings(notice);
    State& state = ensureState(notice.target_id, notice.start_offset);
    state.view.last_offset = notice.end_offset;

    if (notice.kind == "CANC") {
        if (state.view.status == TargetStatus::Active &&
            state.view.dispatchable) {
            state.view.status = TargetStatus::Revoked;
            state.view.valid = false;
            state.view.dispatchable = false;
            state.view.revoke_reason = notice.category;
            state.view.last_effective_revision = state.field_revision;
            state.cancel_revision = notice.revision;
            state.early_pending = false;

            LatencySample sample;
            sample.target_id = notice.target_id;
            sample.doc_id = notice.doc_id;
            sample.reason = notice.category;
            sample.end_offset = notice.end_offset;
            sample.revision = notice.revision;
            sample.latency_ns = steadyNowNs() - arrival_ns;
            latencies_.push_back(std::move(sample));
            return &latencies_.back();
        }

        if (state.view.status == TargetStatus::Revoked) {
            findings_.push_back({
                "DUPLICATE_REVOKE", notice.target_id,
                "repeated revocation for an already revoked target",
                notice.start_offset, 0});
            if (!notice.category.empty()) state.view.revoke_reason = notice.category;
            state.cancel_revision = std::max(state.cancel_revision, notice.revision);
            return nullptr;
        }

        // A revocation can arrive before any complete candidate result. Keep
        // the target explicitly non-dispatchable and mark it for correction.
        state.view.status = TargetStatus::PendingCorrection;
        state.view.valid = false;
        state.view.dispatchable = false;
        state.view.revoke_reason = notice.category;
        state.cancel_revision = std::max(state.cancel_revision, notice.revision);
        state.early_pending = true;
        if (state.view.pending_since_offset == 0) {
            state.view.pending_since_offset = notice.start_offset;
        }
        findings_.push_back({
            "EARLY_REVOKE_PENDING", notice.target_id,
            "revocation arrived before the target original result",
            notice.start_offset, 0});
        return nullptr;
    }

    const bool stale_field_revision =
        state.has_field_snapshot && notice.revision < state.field_revision;
    if (stale_field_revision) {
        findings_.push_back({
            "LATE_REVISION_IGNORED", notice.target_id,
            "lower revision " + std::to_string(notice.revision) +
                " arrived after revision " +
                std::to_string(state.field_revision),
            notice.start_offset, 0});
        return nullptr;
    }

    if (state.view.status == TargetStatus::Revoked) {
        if (notice.kind == "CONF" && notice.revision > state.cancel_revision) {
            promoteToActive(state, notice);
            return nullptr;
        }
        findings_.push_back({
            "POST_REVOKE_NOTICE_IGNORED", notice.target_id,
            "a non-reconfirm or stale notice cannot clear revocation",
            notice.start_offset, 0});
        return nullptr;
    }

    if (state.view.status == TargetStatus::PendingCorrection) {
        if (notice.kind == "CONF" && notice.revision > state.cancel_revision) {
            promoteToActive(state, notice);
            return nullptr;
        }
        if (notice.kind == "CAND" || notice.kind == "REV") {
            // The original result is attached for inspection, but the target
            // remains blocked until a newer explicit reconfirmation settles
            // the early revocation marker.
            applyFieldSnapshot(state, notice);
            state.view.status = TargetStatus::PendingCorrection;
            state.view.valid = false;
            state.view.dispatchable = false;
            return nullptr;
        }
        findings_.push_back({
            "PENDING_CORRECTION_UNRESOLVED", notice.target_id,
            "stale or unrelated notice does not clear early revocation",
            notice.start_offset, 0});
        return nullptr;
    }

    if (state.view.status == TargetStatus::Truncated) {
        // A later complete block with the same identifier supersedes the
        // EOF/interrupted partial ledger entry.
        state.view.fields.clear();
    }

    promoteToActive(state, notice);
    return nullptr;
}

void Rectifier::recordTruncated(
    const std::string& target_id,
    std::uint64_t start_offset,
    std::uint64_t tail_offset,
    const std::vector<FieldValue>& partial_fields) {
    State& state = ensureState(target_id, start_offset);
    state.view.status = TargetStatus::Truncated;
    state.view.valid = false;
    state.view.dispatchable = false;
    state.view.quality = QualityClass::TruncatedTarget;
    state.view.first_offset = std::min(state.view.first_offset, start_offset);
    state.view.last_offset = tail_offset;
    state.view.fields = partial_fields;
    findings_.push_back({
        "TRUNCATED_TARGET", target_id,
        "target block reached EOF or resynchronization without END marker",
        start_offset, tail_offset});
}

TargetView Rectifier::lookup(std::string_view target_id) const {
    auto it = states_.find(std::string(target_id));
    if (it == states_.end()) {
        TargetView missing;
        missing.target_id = std::string(target_id);
        missing.status = TargetStatus::Unknown;
        missing.known = false;
        return missing;
    }
    return it->second.view;
}

bool Rectifier::known(std::string_view target_id) const {
    return states_.find(std::string(target_id)) != states_.end();
}

std::vector<TargetView> Rectifier::targets() const {
    std::vector<TargetView> result;
    result.reserve(order_.size());
    for (const std::string& id : order_) {
        result.push_back(states_.at(id).view);
    }
    return result;
}

Summary Rectifier::summary() const {
    Summary result;
    for (const std::string& id : order_) {
        const TargetView& view = states_.at(id).view;
        switch (view.status) {
            case TargetStatus::Active:
                ++result.active;
                if (view.dispatchable) {
                    ++result.dispatchable;
                    ++result.categories[view.summary_category];
                    if (!view.declared_category.empty() &&
                        view.summary_category == "其他" &&
                        view.declared_category != "其他") {
                        ++result.unknown_category;
                    }
                }
                break;
            case TargetStatus::Revoked: ++result.revoked; break;
            case TargetStatus::PendingCorrection: ++result.pending_correction; break;
            case TargetStatus::Truncated: ++result.truncated; break;
            case TargetStatus::Unknown: break;
        }
    }
    return result;
}

LatencyReport Rectifier::latencyReport() const {
    LatencyReport report;
    report.count = latencies_.size();
    if (latencies_.empty()) return report;
    std::vector<std::int64_t> values;
    values.reserve(latencies_.size());
    for (const LatencySample& sample : latencies_) {
        values.push_back(sample.latency_ns);
    }
    std::sort(values.begin(), values.end());
    report.min_ns = values.front();
    report.max_ns = values.back();
    auto percentile = [&](double fraction) {
        std::size_t index = static_cast<std::size_t>(
            std::ceil(fraction * static_cast<double>(values.size())) - 1.0);
        index = std::min(index, values.size() - 1);
        return values[index];
    };
    report.p50_ns = percentile(0.50);
    report.p95_ns = percentile(0.95);
    report.p99_ns = percentile(0.99);
    return report;
}

}  // namespace astro
