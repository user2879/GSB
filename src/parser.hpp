// Streaming parser for the transient-notification wire format defined in
// SPEC.md. Bytes are fed in arbitrary chunk boundaries; all state advances
// only on complete lines / complete records so results are independent of the
// transport framing. Records are committed atomically at their separator.
#pragma once
#include "json.hpp"
#include <cstdint>
#include <cstdlib>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tns {

struct Target {
    bool active = false;
    std::string reason;                 // last revoke reason code
    std::vector<std::pair<std::string, std::string>> props; // ordered
    size_t order = 0;                   // first-seen order
};

struct Anomaly {
    uint64_t offset;
    std::string category;
    std::string target;
};

struct Incomplete {
    std::string target;
    uint64_t offset;
};

struct Counters {
    uint64_t bytes = 0;
    uint64_t projection_events = 0;
    uint64_t anomaly_count = 0;
    uint64_t incomplete_count = 0;
};

class Parser {
public:
    Parser(std::ostream* projection, std::ostream* anomalies)
        : proj_(projection), anom_(anomalies) {
        targets_.reserve(4096);
        order_.reserve(4096);
        anomalies_.reserve(256);
        unknownRevokes_.reserve(256);
        rec_.params.reserve(8);
        lineBuf_.reserve(256);
        scratchLine_.reserve(256);
        decodeBuf_.reserve(256);
    }

    void feed(const char* data, size_t n);
    void finish();   // call once after the final byte; flushes incomplete state
    void writeFinal(std::ostream& out) const;
    const Counters& counters() const { return counters_; }

private:
    enum class Stage { Idle, Header, Params };

    struct Record {
        std::string tag;
        std::string target;
        std::string time;
        std::string ra;
        std::string dec;
        std::string mag;
        std::vector<std::pair<std::string, std::string>> params;
        bool bad = false;
        std::string badCategory;
    };

    std::ostream* proj_;
    std::ostream* anom_;

    std::string lineBuf_;
    std::string scratchLine_;   // reusable line buffer, capacity retained
    std::string decodeBuf_;     // reusable decode output
    std::string decodeCat_;     // reusable decode error category
    uint64_t lineStart_ = 0;          // byte offset of current line's first byte
    uint64_t totalBytes_ = 0;

    Stage stage_ = Stage::Idle;
    bool inRecord_ = false;
    bool dead_ = false;               // current record is anomalous / malformed
    uint64_t recStart_ = 0;
    Record rec_;

    std::unordered_map<std::string, Target> targets_;
    std::vector<std::string> order_;  // first-seen target order
    std::vector<Anomaly> anomalies_;
    std::vector<Incomplete> incomplete_;
    std::vector<std::string> unknownRevokes_;
    Counters counters_;

    void handleLine(const std::string& line);
    void resetRecord();
    bool isSeparator(std::string_view line) const;
    static bool isBlank(std::string_view line);
    static bool isTagLine(std::string_view line);
    void startRecord(std::string_view line, uint64_t off);
    void paramLine(std::string_view line);
    void terminateRecord();
    void commitRecord();
    void markBad(const std::string& category);
    void emitAnomaly(uint64_t off, const std::string& category,
                     const std::string& target);
    void emitProjection(const std::string& target, const std::string& change,
                        const std::string& key, const std::string& value);
    Target* findTarget(const std::string& id);
    static void putProp(Target& t, const std::string& k, const std::string& v);

    // Decode escape sequences into UTF-8. Returns false and sets category on
    // the first lexical error (bad escape / lone surrogate).
    static bool decodeValue(std::string_view in, std::string& out,
                            std::string& category);
    static void appendCodePoint(uint32_t cp, std::string& out);
    static int hexVal(char c);
};

} // namespace tns
