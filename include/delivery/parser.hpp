#pragma once
#include "delivery/json.hpp"
#include "delivery/spool.hpp"
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace delivery {

struct Position {
    std::string file;
    uint64_t offset = 0;
    uint64_t logical = 0;
};

struct FileRange {
    std::string name;
    uint64_t logicalStart = 0;
    uint64_t size = 0;
};

struct ParserStats {
    uint64_t bytes = 0;
    uint64_t files = 0;
    uint64_t deliveries = 0;
    uint64_t errors = 0;
    uint64_t pending = 0;
    uint64_t rawBytes = 0;
    uint64_t maxLineBytes = 0;
};

struct ParserOptions {
    size_t maxLineBytes = 64u * 1024u * 1024u;
    size_t spoolMemoryBytes = 4u * 1024u * 1024u;
    bool includeRaw = true;
};

class Parser {
public:
    Parser(std::ostream* deliveries, std::ostream* errors,
           ParserOptions options = {});

    // Register a rotation file before feeding its bytes. The logical offset is
    // the byte position of its first byte in the concatenated stream.
    void beginFile(std::string name, uint64_t size, uint64_t logicalStart);
    void feed(const char* data, size_t n);
    void finish();

    void writePendingJsonl(std::ostream& out);
    Position positionAt(uint64_t logical) const;
    const ParserStats& stats() const { return stats_; }
    bool hasPending() const { return inRecord_; }

private:
    struct Fault {
        std::string category;
        std::string message;
        uint64_t logical = 0;
    };

    struct Decoded {
        bool ok = true;
        std::string value;
        std::string category;
        std::string message;
        size_t errorOffset = 0;
    };

    void onLine(std::string_view rawLine, bool hadLf);
    void processBody(std::string_view line);
    void processInlineStatements(std::string_view text, size_t sourceOffset);
    void processStatus(std::string_view line);
    void processEnd(std::string_view line);
    void beginRecord(std::string_view line);
    void finishRecord(const Position& endLine, uint64_t endCompleteLogical);
    void abortRecordBeforeNewBegin(uint64_t newBeginLogical);
    void resetRecord();
    void captureRaw(std::string_view rawLine, bool hadLf);
    void markFault(std::string category, std::string message,
                   uint64_t logical);
    void emitFault(const std::string& category, const std::string& message,
                   uint64_t logical, const std::string& deliveryId,
                   const Position* recordStart);
    void emitUnclosed();
    void appendParamBlock(std::string_view rawName, const Decoded& name);
    void appendParamBlockEmpty(std::string_view rawName, const Decoded& name);
    void closeParamBlock();
    void appendParamScalar(std::string_view rawKey, const Decoded& key,
                           std::string_view rawValue, const Decoded& value,
                           std::string_view lineLiteral);
    void appendStatus(const Decoded& source, const Decoded& state,
                      const Decoded& message, std::string_view lineLiteral);
    void writeDelivery(const Position& endLine, uint64_t endCompleteLogical);
    void writePositionFields(std::ostream& out, const char* prefix,
                             const Position& p) const;
    static void writeSpoolAsJsonString(std::ostream& out, Spool& spool);
    static void appendSpoolAsJsonString(std::string& out, Spool& spool);

    static Decoded decodeEscaped(std::string_view input);
    static bool isBlank(std::string_view line);
    static std::string_view trimUnescaped(std::string_view s);
    static std::string_view trimLeftUnescaped(std::string_view s);
    static bool isEscapedAt(std::string_view s, size_t pos);
    static size_t findUnescaped(std::string_view s, char needle,
                                size_t from = 0);
    static size_t findLastUnescaped(std::string_view s, char needle);
    static bool prefixMarker(std::string_view line, std::string_view marker,
                             size_t* after);
    static bool isBeginLine(std::string_view line);
    static bool isEndLine(std::string_view line);
    static bool isStatusLine(std::string_view line);
    static void appendCodePoint(uint32_t cp, std::string& out);
    static int hexValue(char c);
    static bool splitThreePipes(std::string_view line, size_t firstPipe,
                                std::string_view* a, std::string_view* b,
                                std::string_view* c, size_t* thirdEnd);
    static std::string fieldCountMessage(std::string_view marker);
    void addSpoolJsonChunk(std::string& out, std::string_view chunk);

    std::ostream* deliveries_ = nullptr;
    std::ostream* errors_ = nullptr;
    ParserOptions options_;

    std::vector<FileRange> files_;
    uint64_t bytesConsumed_ = 0;
    uint64_t lineStartLogical_ = 0;
    uint64_t currentLineEndLogical_ = 0;
    std::string lineBuf_;
    bool discardingLongLine_ = false;

    bool inRecord_ = false;
    bool bad_ = false;
    Fault firstFault_;
    Position recordStart_;
    std::string deliveryId_;
    std::string endStatus_;
    uint64_t recordLineCount_ = 0;

    // Streaming JSON fragments for the current record. Large fragments spill
    // to anonymous temporary files and never accumulate across records.
    Spool raw_;
    Spool params_;
    Spool entries_;
    Spool statuses_;
    std::vector<std::string> blockPath_;
    std::vector<bool> blockHasChild_;
    bool firstEntry_ = true;
    bool firstStatus_ = true;

    ParserStats stats_;
};

} // namespace delivery
