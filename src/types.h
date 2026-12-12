#pragma once
// Shared domain types and parsing helpers for the dispatch kernel.
#include <cstdint>
#include <string>
#include <vector>

namespace bike {

// Change record types. The numeric order is the canonical deterministic
// tie-break applied to several changes that share the same station and second.
enum Type : uint8_t {
    T_ADJUST = 0, // capacity adjustment
    T_ENABLE = 1, // station re-enabled
    T_DISABLE = 2, // station disabled
    T_RETURN = 3, // bikes returned into docks
    T_BORROW = 4, // bikes borrowed out
};

Type parse_type(const std::string& token);
const char* type_name(Type t);

// Raw change record exactly as it arrives. Arrival order is arbitrary; the
// engine normalises everything, so results never depend on input ordering.
struct Record {
    uint32_t sid;
    int64_t ts;
    Type type;
    int32_t qty;
    int32_t shift;
};

// One query window over a set of stations. Stations are kept in the order read
// and sorted once at parse time for a stable ascending output.
struct Query {
    int64_t lo;
    int64_t hi;
    std::vector<uint32_t> sids;
};

struct Reject {
    uint32_t sid;
    int64_t ts;
    Type type;
    int32_t qty;
    int32_t shift;
    // DISABLED_ACTIVITY: a borrow/return arriving while the station is disabled.
    // ZERO_CAPACITY: a borrow/return arriving while capacity is zero (enabled).
    bool disabled;
};

// A half-open capacity-violation segment [start, end); end == kOpenEnd means
// the violation is still open at the end of the processed stream.
constexpr int64_t kOpenEnd = INT64_MIN;

struct Violation {
    uint32_t sid;
    int64_t start;
    int64_t end;
};

// Fast line splitter without allocating substrings per field.
class LineSplitter {
public:
    explicit LineSplitter(char sep = ' ') : sep_(sep) {}
    void reset(const char* p, const char* e) {
        p_ = p;
        e_ = e;
    }
    bool next(const char*& tok, size_t& len) {
        if (p_ >= e_) return false;
        while (p_ < e_ && *p_ == sep_) ++p_;
        if (p_ >= e_) return false;
        tok = p_;
        while (p_ < e_ && *p_ != sep_) ++p_;
        len = static_cast<size_t>(p_ - tok);
        return true;
    }

private:
    char sep_;
    const char* p_ = nullptr;
    const char* e_ = nullptr;
};

std::string trim_line(const std::string& line);
bool is_blank_or_comment(const std::string& line);

} // namespace bike
