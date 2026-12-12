// AstroNotify/1 deterministic corpus generator with an independent expected
// ledger (manifest). The oracle in this file is a separate implementation of
// the settlement rules; it intentionally does not include rectifier.hpp, so
// acceptance.py can cross-check the C++ kernel against a second implementation.

#include "astro/json.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

const std::vector<std::string> kKnownCategories = {
    "超新星", "快速射电暴", "伽马暴", "新星", "变星", "引力波事件"};

const std::vector<std::string> kUnknownCategories = {
    "谜之候选", "未知瞬变", "AT-Unknown", "未分类爆发现象"};

const std::vector<std::string> kChineseNames = {
    "猎户座候选", "天鹅座暂现源", "仙女座变光", "武仙座突增",
    "天琴座脉冲", "船底座新星", "半人马座耀发", "大熊座瞬变"};

const std::vector<std::string> kCancelReasons = {
    "DATA_QUALITY", "FALSE_ALARM", "DUPLICATE", "SCHEDULE_CONFLICT",
    "INSTRUMENT_ARTIFACT", "CROSS_CHECK_FAILED"};

enum WireStyle : int { STYLE_PLAIN = 0, STYLE_ESCAPED = 1, STYLE_MIXED = 2 };

std::string padNumber(std::uint64_t value, int width) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%0*llu", width,
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

// Wire encoder used by the generator. It mirrors the AstroNotify/1 escape
// rules but is written independently from codec.cpp.
std::string encodeWireValue(const std::string& utf8, int style,
                            std::mt19937_64& rng) {
    std::string output;
    output.reserve(utf8.size() * 2);
    std::size_t i = 0;
    while (i < utf8.size()) {
        unsigned char byte = static_cast<unsigned char>(utf8[i]);
        if (byte == '\\') { output += "\\\\"; ++i; continue; }
        if (byte == '"') { output += "\\\""; ++i; continue; }
        if (byte == '\n') { output += "\\n"; ++i; continue; }
        if (byte == '\r') { output += "\\r"; ++i; continue; }
        if (byte == '\t') { output += "\\t"; ++i; continue; }
        if (byte < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                          static_cast<unsigned>(byte));
            output += buffer;
            ++i;
            continue;
        }
        if (byte < 0x80) { output.push_back(static_cast<char>(byte)); ++i; continue; }

        std::uint32_t code_point = 0;
        std::size_t length = 0;
        if ((byte & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            code_point = byte & 0x1F; length = 2;
        } else if ((byte & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            code_point = byte & 0x0F; length = 3;
        } else if ((byte & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            code_point = byte & 0x07; length = 4;
        } else {
            output.push_back(static_cast<char>(byte));
            ++i;
            continue;
        }
        bool valid = true;
        for (std::size_t j = 1; j < length; ++j) {
            unsigned char continuation =
                static_cast<unsigned char>(utf8[i + j]);
            if ((continuation & 0xC0) != 0x80) { valid = false; break; }
            code_point = (code_point << 6) | (continuation & 0x3F);
        }
        if (!valid) { output.push_back(static_cast<char>(byte)); ++i; continue; }

        bool escape = (style == STYLE_ESCAPED);
        if (style == STYLE_MIXED) escape = (rng() & 1U) != 0;
        if (!escape) {
            output.append(utf8, i, length);
        } else if (code_point > 0xFFFF) {
            std::uint32_t adjusted = code_point - 0x10000;
            std::uint32_t high = 0xD800 + (adjusted >> 10);
            std::uint32_t low = 0xDC00 + (adjusted & 0x3FF);
            char buffer[24];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x\\u%04x",
                          static_cast<unsigned>(high),
                          static_cast<unsigned>(low));
            output += buffer;
        } else {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                          static_cast<unsigned>(code_point));
            output += buffer;
        }
        i += length;
    }
    return output;
}

std::string makePaddingNote(std::uint64_t target_bytes,
                           std::mt19937_64& rng) {
    static const char* words[] = {
        "flux", "band", "exposure", "cadence", "calib", "stack",
        "query", "epoch", "phot", "spec", "seeing", "gain"};
    std::string note = "observation-note 观测记录 ";
    while (note.size() < target_bytes) {
        note += words[rng() % (sizeof(words) / sizeof(words[0]))];
        note.push_back('-');
        note += std::to_string(rng() % 1000000U);
        note.push_back(' ');
    }
    return note;
}

struct WireField {
    std::string key;
    std::string value;
    int style = STYLE_PLAIN;
};

struct Event {
    std::string doc_id;
    std::string kind;
    std::string target_id;
    std::uint64_t revision = 1;
    std::string category;
    std::string issued_at;
    std::vector<WireField> fields;
};

struct LocatedField {
    std::string key;
    std::string text;
    std::uint64_t line_offset = 0;
    std::uint64_t value_offset = 0;
};

struct BlockLocation {
    std::uint64_t start_offset = 0;
    std::uint64_t end_offset = 0;
    std::vector<LocatedField> fields;
};

struct TruncatedTail {
    Event header;
    WireField complete_field;
    WireField dangling_field;
    std::string target_id;
};

class StreamWriter {
public:
    explicit StreamWriter(std::mt19937_64& rng) : rng_(rng) {}

    std::uint64_t size() const { return static_cast<std::uint64_t>(bytes_.size()); }
    const std::string& bytes() const { return bytes_; }

    BlockLocation emitBlock(const Event& event) {
        BlockLocation location;
        location.start_offset = size();
        bytes_ += "ASTRO|1|";
        bytes_ += event.doc_id;
        bytes_.push_back('|');
        bytes_ += event.kind;
        bytes_.push_back('|');
        bytes_ += event.target_id;
        bytes_.push_back('|');
        bytes_ += std::to_string(event.revision);
        bytes_.push_back('|');
        bytes_ += event.category;
        bytes_.push_back('|');
        bytes_ += event.issued_at;
        bytes_.push_back('\n');

        for (const WireField& field : event.fields) {
            LocatedField located;
            located.key = field.key;
            located.text = field.value;
            located.line_offset = size();
            bytes_ += field.key;
            bytes_.push_back('=');
            located.value_offset = size();
            bytes_ += encodeWireValue(field.value, field.style, rng_);
            bytes_.push_back('\n');
            location.fields.push_back(std::move(located));
        }

        bytes_ += "END|";
        bytes_ += event.doc_id;
        bytes_.push_back('\n');
        location.end_offset = size();
        return location;
    }

    struct TruncLocation {
        std::uint64_t start_offset = 0;
        std::uint64_t tail_offset = 0;
        std::vector<LocatedField> complete_fields;
    };

    TruncLocation emitTruncatedTail(const TruncatedTail& tail) {
        TruncLocation location;
        location.start_offset = size();
        const Event& header = tail.header;
        bytes_ += "ASTRO|1|";
        bytes_ += header.doc_id;
        bytes_.push_back('|');
        bytes_ += header.kind;
        bytes_.push_back('|');
        bytes_ += header.target_id;
        bytes_.push_back('|');
        bytes_ += std::to_string(header.revision);
        bytes_.push_back('|');
        bytes_ += header.category;
        bytes_.push_back('|');
        bytes_ += header.issued_at;
        bytes_.push_back('\n');

        LocatedField complete;
        complete.key = tail.complete_field.key;
        complete.text = tail.complete_field.value;
        complete.line_offset = size();
        bytes_ += tail.complete_field.key;
        bytes_.push_back('=');
        complete.value_offset = size();
        bytes_ += encodeWireValue(tail.complete_field.value,
                                  tail.complete_field.style, rng_);
        bytes_.push_back('\n');
        location.complete_fields.push_back(std::move(complete));

        // Dangling final line: no LF and no END marker -> whole block truncated.
        bytes_ += tail.dangling_field.key;
        bytes_.push_back('=');
        bytes_ += encodeWireValue(tail.dangling_field.value,
                                  tail.dangling_field.style, rng_);
        location.tail_offset = size();
        return location;
    }

private:
    std::string bytes_;
    std::mt19937_64& rng_;
};

enum OracleStatus {
    OS_UNKNOWN = 0, OS_ACTIVE = 1, OS_REVOKED = 2,
    OS_PENDING = 3, OS_TRUNCATED = 4
};

enum OracleQuality {
    OQ_OK = 0, OQ_EMPTY = 1, OQ_SINGLE = 2, OQ_TRUNCATED = 3
};

struct OracleState {
    std::string id;
    std::string declared_category;
    std::string summary_category;
    std::string revoke_reason;
    std::uint64_t revision = 0;
    std::uint64_t last_effective_revision = 0;
    std::uint64_t first_offset = 0;
    std::uint64_t last_offset = 0;
    std::uint64_t pending_since_offset = 0;
    int status = OS_UNKNOWN;
    int quality = OQ_OK;
    bool known = false;
    bool valid = false;
    bool dispatchable = false;
    std::vector<LocatedField> fields;
    std::uint64_t field_revision = 0;
    std::uint64_t cancel_revision = 0;
    bool has_field_snapshot = false;
};

struct OracleFinding {
    std::string category;
    std::string target_id;
    std::string detail;
    std::uint64_t offset = 0;
    std::uint64_t field_offset = 0;
};

struct OracleLatency {
    std::string target_id;
    std::string doc_id;
    std::string reason;
    std::uint64_t end_offset = 0;
    std::uint64_t revision = 0;
};

class OracleLedger {
public:
    explicit OracleLedger(std::vector<std::string> categories)
        : known_categories_(std::move(categories)) {}

    const std::vector<std::string>& order() const { return order_; }
    const std::unordered_map<std::string, OracleState>& states() const {
        return states_;
    }
    const std::vector<OracleFinding>& findings() const { return findings_; }
    const std::vector<OracleLatency>& latencies() const { return latencies_; }
    std::uint64_t notice_count() const { return notice_count_; }

    std::string categoryFor(const std::string& declared) const {
        if (declared.empty()) return "其他";
        for (const std::string& known : known_categories_) {
            if (known == declared) return declared;
        }
        return "其他";
    }

    void apply(const Event& event, const BlockLocation& location) {
        ++notice_count_;
        addQualityFindings(event, location);
        OracleState& state = ensureState(event.target_id, location.start_offset);
        state.last_offset = location.end_offset;

        if (event.kind == "CANC") {
            applyCancel(state, event, location);
            return;
        }

        const bool stale = state.has_field_snapshot &&
                           event.revision < state.field_revision;
        if (stale) {
            addFinding("LATE_REVISION_IGNORED", event.target_id,
                       "lower revision arrived after a higher one",
                       location.start_offset, 0);
            return;
        }

        if (state.status == OS_REVOKED) {
            if (event.kind == "CONF" && event.revision > state.cancel_revision) {
                promoteToActive(state, event, location);
                return;
            }
            addFinding("POST_REVOKE_NOTICE_IGNORED", event.target_id,
                       "notice cannot clear revocation",
                       location.start_offset, 0);
            return;
        }

        if (state.status == OS_PENDING) {
            if (event.kind == "CONF" && event.revision > state.cancel_revision) {
                promoteToActive(state, event, location);
                return;
            }
            if (event.kind == "CAND" || event.kind == "REV") {
                applyFieldSnapshot(state, event, location);
                state.status = OS_PENDING;
                state.valid = false;
                state.dispatchable = false;
                return;
            }
            addFinding("PENDING_CORRECTION_UNRESOLVED", event.target_id,
                       "notice does not clear early revocation",
                       location.start_offset, 0);
            return;
        }

        if (state.status == OS_TRUNCATED) state.fields.clear();
        promoteToActive(state, event, location);
    }

    void recordTruncated(const std::string& target_id,
                         std::uint64_t start_offset,
                         std::uint64_t tail_offset,
                         const std::vector<LocatedField>& partial) {
        OracleState& state = ensureState(target_id, start_offset);
        state.status = OS_TRUNCATED;
        state.valid = false;
        state.dispatchable = false;
        state.quality = OQ_TRUNCATED;
        state.first_offset = std::min(state.first_offset, start_offset);
        state.last_offset = tail_offset;
        state.fields = partial;
        addFinding("TRUNCATED_TARGET", target_id,
                    "block ended without END marker", start_offset, tail_offset);
    }

    struct Summary {
        std::uint64_t dispatchable = 0;
        std::uint64_t active = 0;
        std::uint64_t revoked = 0;
        std::uint64_t pending = 0;
        std::uint64_t truncated = 0;
        std::uint64_t unknown_category = 0;
        std::map<std::string, std::uint64_t> categories;
    };

    Summary summary() const {
        Summary result;
        for (const std::string& id : order_) {
            const OracleState& state = states_.at(id);
            if (state.status == OS_ACTIVE) {
                ++result.active;
                if (state.dispatchable) {
                    ++result.dispatchable;
                    ++result.categories[state.summary_category];
                    if (!state.declared_category.empty() &&
                        state.summary_category == "其他" &&
                        state.declared_category != "其他") {
                        ++result.unknown_category;
                    }
                }
            } else if (state.status == OS_REVOKED) {
                ++result.revoked;
            } else if (state.status == OS_PENDING) {
                ++result.pending;
            } else if (state.status == OS_TRUNCATED) {
                ++result.truncated;
            }
        }
        return result;
    }

private:
    OracleState& ensureState(const std::string& id, std::uint64_t offset) {
        auto it = states_.find(id);
        if (it == states_.end()) {
            OracleState state;
            state.id = id;
            state.known = true;
            state.first_offset = offset;
            auto inserted = states_.emplace(id, std::move(state));
            order_.push_back(id);
            return inserted.first->second;
        }
        if (it->second.first_offset == 0) it->second.first_offset = offset;
        return it->second;
    }

    void addFinding(const std::string& category, const std::string& target_id,
                    const std::string& detail, std::uint64_t offset,
                    std::uint64_t field_offset) {
        findings_.push_back({category, target_id, detail, offset, field_offset});
    }

    void addQualityFindings(const Event& event, const BlockLocation& location) {
        if (event.kind == "CANC") return;
        for (const LocatedField& field : location.fields) {
            if (field.text.empty()) {
                addFinding("EMPTY_FIELD", event.target_id,
                            "empty value for field " + field.key,
                            field.value_offset, field.line_offset);
            }
        }
        if (location.fields.empty()) {
            addFinding("EMPTY_FIELD", event.target_id,
                       "document contains no attribute fields",
                       location.start_offset, 0);
        } else if (location.fields.size() == 1 &&
                   !location.fields.front().text.empty()) {
            addFinding("SINGLE_FIELD", event.target_id,
                        "document contains exactly one field",
                        location.fields.front().line_offset,
                        location.fields.front().value_offset);
        }
        if (!event.category.empty() &&
            categoryFor(event.category) != event.category) {
            addFinding("UNKNOWN_CATEGORY", event.target_id,
                       "declared category is outside the orchestration list",
                       location.start_offset, 0);
        } else if (event.category.empty() && event.kind != "CANC") {
            addFinding("UNKNOWN_CATEGORY", event.target_id,
                       "empty candidate category grouped as 其他",
                       location.start_offset, 0);
        }
    }

    void applyFieldSnapshot(OracleState& state, const Event& event,
                            const BlockLocation& location) {
        state.fields = location.fields;
        state.declared_category = event.category;
        state.summary_category = categoryFor(event.category);
        state.revision = event.revision;
        state.last_offset = location.end_offset;
        state.field_revision = event.revision;
        state.has_field_snapshot = true;
        bool has_empty_value = false;
        for (const LocatedField& field : state.fields) {
            if (field.text.empty()) has_empty_value = true;
        }
        if (has_empty_value || state.fields.empty()) {
            state.quality = OQ_EMPTY;
        } else if (state.fields.size() == 1) {
            state.quality = OQ_SINGLE;
        } else {
            state.quality = OQ_OK;
        }
    }

    void promoteToActive(OracleState& state, const Event& event,
                         const BlockLocation& location) {
        applyFieldSnapshot(state, event, location);
        state.status = OS_ACTIVE;
        state.valid = true;
        state.dispatchable = true;
        state.revoke_reason.clear();
        state.last_effective_revision = event.revision;
        state.pending_since_offset = 0;
    }

    void applyCancel(OracleState& state, const Event& event,
                     const BlockLocation& location) {
        if (state.status == OS_ACTIVE && state.dispatchable) {
            state.status = OS_REVOKED;
            state.valid = false;
            state.dispatchable = false;
            state.revoke_reason = event.category;
            state.last_effective_revision = state.field_revision;
            state.cancel_revision = event.revision;
            latencies_.push_back(
                {state.id, event.doc_id, event.category,
                 location.end_offset, event.revision});
            return;
        }
        if (state.status == OS_REVOKED) {
            addFinding("DUPLICATE_REVOKE", state.id,
                       "repeated revocation for an already revoked target",
                       location.start_offset, 0);
            if (!event.category.empty()) state.revoke_reason = event.category;
            state.cancel_revision = std::max(state.cancel_revision,
                                             event.revision);
            return;
        }
        state.status = OS_PENDING;
        state.valid = false;
        state.dispatchable = false;
        state.revoke_reason = event.category;
        state.cancel_revision = std::max(state.cancel_revision, event.revision);
        if (state.pending_since_offset == 0) {
            state.pending_since_offset = location.start_offset;
        }
        addFinding("EARLY_REVOKE_PENDING", state.id,
                   "revocation arrived before the original result",
                   location.start_offset, 0);
    }

    std::vector<std::string> known_categories_;
    std::unordered_map<std::string, OracleState> states_;
    std::vector<std::string> order_;
    std::vector<OracleFinding> findings_;
    std::vector<OracleLatency> latencies_;
    std::uint64_t notice_count_ = 0;
};

class DocFactory {
public:
    Event make(const std::string& kind, const std::string& target_id,
               std::uint64_t revision, const std::string& category,
               std::vector<WireField> fields) {
        Event event;
        event.doc_id = "DOC-" + padNumber(++counter_, 6);
        event.kind = kind;
        event.target_id = target_id;
        event.revision = revision;
        event.category = category;
        event.issued_at = "2026-12-12T08:" + padNumber((counter_ / 60) % 60, 2) +
                          ':' + padNumber(counter_ % 60, 2) + 'Z';
        event.fields = std::move(fields);
        return event;
    }

    Event candidate(const std::string& id, std::uint64_t revision,
                    const std::string& category,
                    std::vector<WireField> fields) {
        return make("CAND", id, revision, category, std::move(fields));
    }

    Event revisionNotice(const std::string& id, std::uint64_t revision,
                         const std::string& category,
                         std::vector<WireField> fields) {
        return make("REV", id, revision, category, std::move(fields));
    }

    Event reconfirm(const std::string& id, std::uint64_t revision,
                    const std::string& category,
                    std::vector<WireField> fields) {
        return make("CONF", id, revision, category, std::move(fields));
    }

    Event cancel(const std::string& id, std::uint64_t revision,
                 const std::string& reason) {
        return make("CANC", id, revision, reason, {});
    }

    std::uint64_t count() const { return counter_; }

private:
    std::uint64_t counter_ = 0;
};

WireField nameField(const std::string& value, int style = STYLE_PLAIN) {
    return {"target_name", value, style};
}

WireField coordsField() {
    return {"coords", "05h35m17s -05d23m28s", STYLE_PLAIN};
}

WireField magnitudeField(const std::string& value = "18.42") {
    return {"magnitude", value, STYLE_PLAIN};
}

WireField classField() {
    return {"spectral_type", "Ia-pec", STYLE_PLAIN};
}

WireField noteField(const std::string& value, int style = STYLE_PLAIN) {
    return {"observation_note", value, style};
}

std::vector<WireField> standardFields(const std::string& name, int name_style,
                                       const std::string& note, int note_style) {
    return {nameField(name, name_style), coordsField(), magnitudeField(),
            classField(), noteField(note, note_style)};
}

void buildFunctional(std::vector<std::vector<Event>>& scripts,
                     TruncatedTail& trunc, DocFactory& docs,
                     std::mt19937_64& rng) {
    (void)rng;
    const std::string tricky_note =
        "路径 C:\\astro\\data\n第二行\t制表\"引号\" \\ end";

    scripts.push_back({docs.candidate(
        "F001", 1, "超新星",
        standardFields("猎户座候选 F001", STYLE_MIXED, tricky_note, STYLE_PLAIN))});
    scripts.push_back({docs.candidate(
        "F002", 1, "谜之候选",
        {nameField("未知类别目标", STYLE_PLAIN), coordsField(), magnitudeField()})});
    scripts.push_back({docs.candidate(
        "F003", 1, "",
        {nameField("空类别目标", STYLE_ESCAPED), coordsField()})});
    scripts.push_back({docs.candidate(
        "F004", 1, "新星",
        {nameField("空值字段目标", STYLE_PLAIN),
         WireField{"peak_flux", "", STYLE_PLAIN}, coordsField()})});
    scripts.push_back({docs.candidate("F005", 1, "超新星", {})});
    scripts.push_back({docs.candidate(
        "F006", 1, "变星", {WireField{"only", "单字段目标", STYLE_PLAIN}})});

    scripts.push_back({docs.candidate(
        "F008", 1, "超新星",
        standardFields("撤销目标-最后生效名", STYLE_PLAIN,
                       "revoked target snapshot note", STYLE_PLAIN)),
        docs.cancel("F008", 2, "DATA_QUALITY")});

    scripts.push_back({docs.candidate(
        "F009", 1, "超新星",
        standardFields("重复撤销目标", STYLE_ESCAPED,
                       "duplicate revoke snapshot", STYLE_PLAIN)),
        docs.cancel("F009", 2, "QUALITY_A"),
        docs.cancel("F009", 3, "SCHEDULE"),
        docs.cancel("F009", 4, "DUPLICATE")});

    scripts.push_back({docs.candidate(
        "F010", 1, "超新星",
        {nameField("初选名", STYLE_PLAIN), coordsField(), magnitudeField()}),
        docs.cancel("F010", 2, "FALSE_ALARM"),
        docs.reconfirm(
            "F010", 3, "快速射电暴",
            {nameField("再确认新名", STYLE_ESCAPED), coordsField(),
             magnitudeField("16.07")})});

    scripts.push_back({docs.candidate(
        "F011", 1, "超新星",
        {nameField("二次撤销目标", STYLE_PLAIN), coordsField(), magnitudeField()}),
        docs.cancel("F011", 2, "DATA_QUALITY"),
        docs.reconfirm(
            "F011", 3, "超新星",
            {nameField("再确认后字段", STYLE_MIXED), coordsField(),
             magnitudeField("17.11")}),
        docs.cancel("F011", 4, "CANCELLED")});

    scripts.push_back({docs.cancel("F012", 1, "EARLY_NOTICE"),
                       docs.candidate(
                           "F012", 2, "超新星",
                           {nameField("迟到原结果", STYLE_PLAIN), coordsField(),
                            magnitudeField()}),
                       docs.reconfirm(
                           "F012", 3, "超新星",
                           {nameField("补正确认后", STYLE_ESCAPED), coordsField(),
                            magnitudeField("15.9")})});

    scripts.push_back({docs.cancel("F013", 5, "EARLY_DATA"),
                       docs.candidate(
                           "F013", 6, "伽马暴",
                           standardFields("待补正原结果", STYLE_PLAIN,
                                          "pending correction original",
                                          STYLE_PLAIN))});

    scripts.push_back({docs.cancel("F014", 10, "EARLY_DATA"),
                       docs.candidate(
                           "F014", 1, "变星",
                           {nameField("低序原结果", STYLE_PLAIN), coordsField()}),
                       docs.reconfirm(
                           "F014", 2, "变星",
                           {nameField("过时再确认", STYLE_PLAIN), coordsField()})});

    scripts.push_back({docs.candidate(
        "F015", 7, "超新星",
        standardFields("高序号原文", STYLE_ESCAPED,
                       "high revision authoritative snapshot", STYLE_PLAIN)),
        docs.revisionNotice(
            "F015", 2, "超新星",
            {nameField("迟到低序号原文", STYLE_PLAIN), coordsField(),
             magnitudeField("19.9")})});

    scripts.push_back({docs.candidate(
        "F016", 1, "新星", {nameField("v1 名称", STYLE_PLAIN), coordsField()}),
        docs.revisionNotice(
            "F016", 2, "新星",
            {nameField("v2 名称", STYLE_PLAIN), coordsField(), magnitudeField()}),
        docs.revisionNotice(
            "F016", 4, "新星",
            {nameField("v4 名称", STYLE_ESCAPED), coordsField(),
             magnitudeField("12.1")}),
        docs.revisionNotice(
            "F016", 3, "新星",
            {nameField("v3 迟到", STYLE_PLAIN), coordsField()})});

    scripts.push_back({docs.cancel("F017", 1, "UNKNOWN_TARGET_REVOKE")});

    scripts.push_back({docs.candidate(
        "TGT-中文-01", 1, "快速射电暴",
        standardFields("中文标识目标 🎯", STYLE_MIXED,
                       "中文编号与 emoji 混合 🌌 序列", STYLE_MIXED)),
        docs.cancel("TGT-中文-01", 2, "DATA_QUALITY")});

    scripts.push_back({docs.candidate(
        "F019-EMOJI", 1, "超新星",
        {nameField("🌌✨中文混合名", STYLE_MIXED),
         noteField("emoji:\\uD83C\\uDF0C and quote \" and backslash \\ end",
                   STYLE_ESCAPED),
         coordsField()})});

    trunc.header = docs.candidate("F007-TRUNC", 1, "新星", {});
    trunc.complete_field = WireField{"target_name", "截断块完整字段", STYLE_PLAIN};
    trunc.dangling_field = WireField{"tail_note", "末尾半截中文", STYLE_PLAIN};
    trunc.target_id = "F007-TRUNC";
}

enum ScaleType {
    SC_PLAIN = 0, SC_CAND_REV, SC_REVOKE, SC_DUP, SC_RECONF, SC_RRR,
    SC_EARLY_RESOLVED, SC_EARLY_OPEN, SC_LATE, SC_SINGLE, SC_EMPTY
};

int pickScaleType(std::mt19937_64& rng) {
    const int roll = static_cast<int>(rng() % 1000U);
    static const int cuts[] = {500, 660, 790, 830, 900, 930, 960, 980, 990, 995};
    for (int type = 0; type < 11; ++type) {
        if (roll < cuts[type]) return type;
    }
    return SC_EMPTY;
}

void buildScale(std::vector<std::vector<Event>>& scripts,
               TruncatedTail& trunc, DocFactory& docs,
               std::mt19937_64& rng, int target_count,
               std::uint64_t note_min, std::uint64_t note_max) {
    for (int index = 0; index < target_count; ++index) {
        const std::string id = "L" + padNumber(static_cast<std::uint64_t>(index), 5);
        const std::string category = [&]() {
            const std::uint64_t roll = rng() % 100U;
            if (roll < 85U) return kKnownCategories[rng() % kKnownCategories.size()];
            if (roll < 97U) return kUnknownCategories[rng() % kUnknownCategories.size()];
            return std::string();
        }();
        const std::string base_name =
            kChineseNames[rng() % kChineseNames.size()] + "-" + id +
            (rng() % 7U == 0 ? " 🌌" : "");
        const int name_style = static_cast<int>(rng() % 3U);
        const std::uint64_t note_len =
            note_min + rng() % (note_max - note_min + 1U);
        const std::string note_text = makePaddingNote(note_len, rng);
        const int note_style = static_cast<int>(rng() % 3U);

        const int type = pickScaleType(rng);
        switch (type) {
            case SC_PLAIN:
                scripts.push_back({docs.candidate(
                    id, 1, category,
                    standardFields(base_name, name_style, note_text, note_style))});
                break;
            case SC_CAND_REV: {
                const std::string note2 = makePaddingNote(
                    note_min + rng() % (note_max - note_min + 1U), rng);
                scripts.push_back({
                    docs.candidate(id, 1, category,
                                    standardFields(base_name, name_style,
                                                   note_text, note_style)),
                    docs.revisionNotice(
                        id, 2, category,
                        standardFields(base_name + "-r2",
                                       static_cast<int>(rng() % 3U), note2,
                                       static_cast<int>(rng() % 3U)))});
                break;
            }
            case SC_REVOKE:
                scripts.push_back({
                    docs.candidate(id, 1, category,
                                   standardFields(base_name, name_style,
                                                  note_text, note_style)),
                    docs.cancel(id, 2, kCancelReasons[rng() % kCancelReasons.size()])});
                break;
            case SC_DUP: {
                const std::string reason_a =
                    kCancelReasons[rng() % kCancelReasons.size()];
                const std::string reason_b =
                    kCancelReasons[rng() % kCancelReasons.size()];
                const std::string reason_c =
                    kCancelReasons[rng() % kCancelReasons.size()];
                scripts.push_back({
                    docs.candidate(id, 1, category,
                                   standardFields(base_name, name_style,
                                                  note_text, note_style)),
                    docs.cancel(id, 2, reason_a),
                    docs.cancel(id, 3, reason_b),
                    docs.cancel(id, 4, reason_c)});
                break;
            }
            case SC_RECONF: {
                const std::string note2 = makePaddingNote(
                    note_min + rng() % (note_max - note_min + 1U), rng);
                scripts.push_back({
                    docs.candidate(id, 1, category,
                                    standardFields(base_name, name_style,
                                                   note_text, note_style)),
                    docs.cancel(id, 2, kCancelReasons[rng() % kCancelReasons.size()]),
                    docs.reconfirm(
                        id, 3, category,
                        standardFields(base_name + "-确认",
                                       static_cast<int>(rng() % 3U), note2,
                                       static_cast<int>(rng() % 3U)))});
                break;
            }
            case SC_RRR: {
                const std::string note2 = makePaddingNote(
                    note_min + rng() % (note_max - note_min + 1U), rng);
                scripts.push_back({
                    docs.candidate(id, 1, category,
                                   standardFields(base_name, name_style,
                                                  note_text, note_style)),
                    docs.cancel(id, 2, kCancelReasons[rng() % kCancelReasons.size()]),
                    docs.reconfirm(
                        id, 3, category,
                        standardFields(base_name + "-再确认",
                                       static_cast<int>(rng() % 3U), note2,
                                       static_cast<int>(rng() % 3U))),
                    docs.cancel(id, 4, kCancelReasons[rng() % kCancelReasons.size()])});
                break;
            }
            case SC_EARLY_RESOLVED:
                scripts.push_back({
                    docs.cancel(id, 1, kCancelReasons[rng() % kCancelReasons.size()]),
                    docs.candidate(id, 2, category,
                                   standardFields(base_name, name_style,
                                                  note_text, note_style)),
                    docs.reconfirm(
                        id, 3, category,
                        standardFields(base_name + "-补正",
                                       static_cast<int>(rng() % 3U),
                                       makePaddingNote(
                                           note_min + rng() % (note_max - note_min + 1U),
                                           rng),
                                       static_cast<int>(rng() % 3U)))});
                break;
            case SC_EARLY_OPEN:
                scripts.push_back({
                    docs.cancel(id, 1, kCancelReasons[rng() % kCancelReasons.size()]),
                    docs.candidate(id, 2, category,
                                   standardFields(base_name, name_style,
                                                  note_text, note_style))});
                break;
            case SC_LATE: {
                const std::string high_note = makePaddingNote(
                    note_min + rng() % (note_max - note_min + 1U), rng);
                scripts.push_back({
                    docs.candidate(id, 7, category,
                                   standardFields(base_name + "-高序",
                                                  STYLE_ESCAPED, high_note,
                                                  STYLE_PLAIN)),
                    docs.revisionNotice(
                        id, 2, category,
                        {nameField(base_name + "-迟到低序", STYLE_PLAIN),
                         coordsField(), magnitudeField()})});
                break;
            }
            case SC_SINGLE:
                scripts.push_back({docs.candidate(
                    id, 1, category, {nameField(base_name, name_style)})});
                break;
            case SC_EMPTY:
                scripts.push_back({docs.candidate(
                    id, 1, category,
                    {nameField(base_name, name_style),
                     WireField{"peak_flux", "", STYLE_PLAIN}, coordsField(),
                     noteField(note_text, note_style)})});
                break;
        }
    }

    // Fixed special coverage independent of the random distribution.
    scripts.push_back({docs.candidate(
        "SPC-中文-01", 1, "快速射电暴",
        standardFields("尺度语料中文标识 🌌", STYLE_MIXED,
                       "special note with 🌌 emoji and \"quote\"",
                       STYLE_ESCAPED)),
        docs.cancel("SPC-中文-01", 2, "DATA_QUALITY")});
    scripts.push_back({docs.candidate(
        "SPC-EMOJI", 1, "超新星",
        {nameField("🎆🧭中文转义覆盖", STYLE_ESCAPED), coordsField()})});
    scripts.push_back({docs.cancel("SPC-EARLY", 9, "EARLY_DATA"),
                        docs.candidate(
                            "SPC-EARLY", 10, "伽马暴",
                            standardFields("尺度待补正", STYLE_PLAIN,
                                            "scale pending note", STYLE_PLAIN))});

    trunc.header = docs.candidate("L-TRUNC-TAIL", 1, "新星", {});
    trunc.complete_field = WireField{"target_name", "尺度末尾截断完整字段", STYLE_MIXED};
    trunc.dangling_field = WireField{"last_note", "尺度末尾半截数据", STYLE_ESCAPED};
    trunc.target_id = "L-TRUNC-TAIL";
}

const char* statusName(int status) {
    switch (status) {
        case OS_ACTIVE: return "ACTIVE";
        case OS_REVOKED: return "REVOKED";
        case OS_PENDING: return "PENDING_CORRECTION";
        case OS_TRUNCATED: return "TRUNCATED";
        default: return "UNKNOWN";
    }
}

const char* qualityName(int quality) {
    switch (quality) {
        case OQ_EMPTY: return "EMPTY_FIELD";
        case OQ_SINGLE: return "SINGLE_FIELD";
        case OQ_TRUNCATED: return "TRUNCATED_TARGET";
        default: return "OK";
    }
}

void writeJsonTarget(std::ostream& out, const OracleState& state) {
    out << "{\"target_id\":" << astro::jsonString(state.id)
        << ",\"declared_category\":" << astro::jsonString(state.declared_category)
        << ",\"category\":" << astro::jsonString(state.summary_category)
        << ",\"revision\":" << state.revision
        << ",\"last_effective_revision\":" << state.last_effective_revision
        << ",\"status\":\"" << statusName(state.status) << '\"'
        << ",\"known\":" << (state.known ? "true" : "false")
        << ",\"valid\":" << (state.valid ? "true" : "false")
        << ",\"dispatchable\":" << (state.dispatchable ? "true" : "false")
        << ",\"quality_class\":\"" << qualityName(state.quality) << '\"'
        << ",\"revoke_reason\":" << astro::jsonString(state.revoke_reason)
        << ",\"first_offset\":" << state.first_offset
        << ",\"last_offset\":" << state.last_offset
        << ",\"pending_since_offset\":" << state.pending_since_offset
        << ",\"fields\":[";
    for (std::size_t i = 0; i < state.fields.size(); ++i) {
        const LocatedField& field = state.fields[i];
        if (i) out << ',';
        out << "{\"key\":" << astro::jsonString(field.key)
            << ",\"text\":" << astro::jsonString(field.text)
            << ",\"line_offset\":" << field.line_offset
            << ",\"value_offset\":" << field.value_offset << '}';
    }
    out << "]}";
}

bool writeFile(const std::filesystem::path& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

void ensureParent(const std::string& path) {
    std::filesystem::path file_path(path);
    std::filesystem::path parent = file_path.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "usage: astro_gen <stream_path> <manifest.json> "
                     "<categories.txt> [functional|standard|large] [seed]\n";
        return 2;
    }
    const std::string stream_path = argv[1];
    const std::string manifest_path = argv[2];
    const std::string categories_path = argv[3];
    const std::string profile = argc > 4 ? argv[4] : "large";
    const std::uint64_t seed =
        argc > 5 ? std::strtoull(argv[5], nullptr, 10) : 20261212ULL;

    ensureParent(stream_path);
    ensureParent(manifest_path);
    ensureParent(categories_path);

    {
        std::ofstream categories(categories_path, std::ios::binary | std::ios::trunc);
        if (!categories) {
            std::cerr << "astro_gen: cannot write categories: " << categories_path << '\n';
            return 1;
        }
        categories << "# AstroNotify/1 orchestration candidate categories\n";
        for (const std::string& category : kKnownCategories) {
            categories << category << '\n';
        }
    }

    std::mt19937_64 rng(seed);
    DocFactory docs;
    std::vector<std::vector<Event>> scripts;
    TruncatedTail trunc;

    if (profile == "functional") {
        buildFunctional(scripts, trunc, docs, rng);
    } else if (profile == "standard") {
        buildScale(scripts, trunc, docs, rng, 700, 6500, 12000);
    } else if (profile == "large") {
        buildScale(scripts, trunc, docs, rng, 1900, 5200, 11800);
    } else {
        std::cerr << "astro_gen: unknown profile: " << profile << '\n';
        return 2;
    }

    StreamWriter writer(rng);
    OracleLedger oracle(kKnownCategories);

    std::vector<std::size_t> cursor(scripts.size(), 0);
    std::size_t emitted = 0;
    while (true) {
        std::vector<std::size_t> active;
        for (std::size_t i = 0; i < scripts.size(); ++i) {
            if (cursor[i] < scripts[i].size()) active.push_back(i);
        }
        if (active.empty()) break;
        const std::size_t chosen = active[rng() % active.size()];
        const Event& event = scripts[chosen][cursor[chosen]++];
        BlockLocation location = writer.emitBlock(event);
        oracle.apply(event, location);
        ++emitted;
    }

    StreamWriter::TruncLocation trunc_location = writer.emitTruncatedTail(trunc);
    oracle.recordTruncated(trunc.target_id, trunc_location.start_offset,
                           trunc_location.tail_offset,
                           trunc_location.complete_fields);

    const std::string stream_bytes = writer.bytes();
    if (!writeFile(stream_path, stream_bytes)) {
        std::cerr << "astro_gen: cannot write stream: " << stream_path << '\n';
        return 1;
    }

    OracleLedger::Summary summary = oracle.summary();
    std::vector<std::string> probes;
    if (profile == "functional") {
        probes = {"F001", "F002", "F003", "F004", "F005", "F006", "F008",
                  "F009", "F010", "F011", "F012", "F013", "F014", "F017",
                  "TGT-中文-01", "F019-EMOJI", "F007-TRUNC",
                  "NEVER-SEEN-PROBE-0001"};
    } else {
        const auto& states = oracle.states();
        for (const std::string& id : oracle.order()) {
            const OracleState& state = states.at(id);
            if (probes.size() < 3 && state.status == OS_ACTIVE &&
                state.fields.size() >= 4) {
                probes.push_back(id);
            }
        }
        for (const std::string& id : oracle.order()) {
            const OracleState& state = states.at(id);
            if (probes.size() < 6 && state.status == OS_REVOKED) {
                probes.push_back(id);
            }
        }
        for (const std::string& id : oracle.order()) {
            const OracleState& state = states.at(id);
            if (probes.size() < 8 && state.status == OS_PENDING) {
                probes.push_back(id);
            }
        }
        probes.push_back("NEVER-SEEN-PROBE-9f3a2c");
    }

    std::ostringstream manifest;
    manifest << "{\n"
             << "  \"profile\":" << astro::jsonString(profile) << ",\n"
             << "  \"seed\":" << seed << ",\n"
             << "  \"bytes\":" << stream_bytes.size() << ",\n"
             << "  \"document_count\":" << oracle.notice_count() << ",\n"
             << "  \"block_count_incl_trunc\":" << (emitted + 1) << ",\n"
             << "  \"target_count\":" << oracle.order().size() << ",\n"
             << "  \"exit_count\":" << oracle.latencies().size() << ",\n"
             << "  \"categories\":[";
    for (std::size_t i = 0; i < kKnownCategories.size(); ++i) {
        if (i) manifest << ',';
        manifest << astro::jsonString(kKnownCategories[i]);
    }
    manifest << "],\n  \"summary\":{"
             << "\"dispatchable\":" << summary.dispatchable
             << ",\"active\":" << summary.active
             << ",\"revoked\":" << summary.revoked
             << ",\"pending_correction\":" << summary.pending
             << ",\"truncated\":" << summary.truncated
             << ",\"unknown_category\":" << summary.unknown_category
             << ",\"categories\":[";
    bool first_category = true;
    for (const auto& [category, count] : summary.categories) {
        if (!first_category) manifest << ',';
        first_category = false;
        manifest << "{\"category\":" << astro::jsonString(category)
                 << ",\"count\":" << count << '}';
    }
    manifest << "]},\n  \"targets\":[\n";
    for (std::size_t i = 0; i < oracle.order().size(); ++i) {
        if (i) manifest << ",\n";
        writeJsonTarget(manifest, oracle.states().at(oracle.order()[i]));
    }
    manifest << "\n  ],\n  \"findings\":[";
    for (std::size_t i = 0; i < oracle.findings().size(); ++i) {
        const OracleFinding& finding = oracle.findings()[i];
        if (i) manifest << ',';
        manifest << "\n    {\"category\":" << astro::jsonString(finding.category)
                 << ",\"target_id\":" << astro::jsonString(finding.target_id)
                 << ",\"detail\":" << astro::jsonString(finding.detail)
                 << ",\"offset\":" << finding.offset
                 << ",\"field_offset\":" << finding.field_offset << '}';
    }
    if (!oracle.findings().empty()) manifest << '\n';
    manifest << "  ],\n  \"latencies\":[";
    for (std::size_t i = 0; i < oracle.latencies().size(); ++i) {
        const OracleLatency& latency = oracle.latencies()[i];
        if (i) manifest << ',';
        manifest << "\n    {\"target_id\":" << astro::jsonString(latency.target_id)
                 << ",\"doc_id\":" << astro::jsonString(latency.doc_id)
                 << ",\"reason\":" << astro::jsonString(latency.reason)
                 << ",\"end_offset\":" << latency.end_offset
                 << ",\"revision\":" << latency.revision << '}';
    }
    if (!oracle.latencies().empty()) manifest << '\n';
    manifest << "  ],\n  \"probes\":[";
    for (std::size_t i = 0; i < probes.size(); ++i) {
        if (i) manifest << ',';
        manifest << astro::jsonString(probes[i]);
    }
    manifest << "]\n}\n";

    if (!writeFile(manifest_path, manifest.str())) {
        std::cerr << "astro_gen: cannot write manifest: " << manifest_path << '\n';
        return 1;
    }

    std::cout << "astro_gen profile=" << profile
              << " seed=" << seed
              << " bytes=" << stream_bytes.size()
              << " documents=" << oracle.notice_count()
              << " targets=" << oracle.order().size()
              << " exits=" << oracle.latencies().size()
              << " findings=" << oracle.findings().size() << '\n';
    return 0;
}
