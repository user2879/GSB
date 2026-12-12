#pragma once
// Local dispatch kernel: ingests out-of-order station change records, merges
// them at their true timestamps, and answers batched time-window queries.
#include <cstdint>
#include <string>
#include <vector>

#include "types.h"

namespace bike {

struct StationResult {
    uint32_t sid;
    int64_t net;
    int64_t min_balance;
    // First moment at which the balance becomes negative inside the window.
    bool has_negative;
    int64_t first_negative_ts;
    // Violations clipped to [lo, hi); fully open violations are closed at hi.
    std::vector<std::pair<int64_t, int64_t>> violations;
};

struct QueryResult {
    size_t index;
    int64_t lo;
    int64_t hi;
    bool zero_length;
    std::vector<StationResult> stations;
};

struct OverviewRow {
    uint32_t sid;
    int64_t net_total;
    int64_t final_balance;
    int64_t min_balance;
    uint64_t event_count;
    bool ever_disabled;
    bool ever_zero_capacity;
    bool referenced_by_query;
};

class Engine {
public:
    Engine() = default;

    // Load and normalise all records and queries. default_capacity applies to
    // stations that never receive an explicit capacity adjustment.
    void load(const std::string& record_path,
              const std::string& query_path,
              int64_t default_capacity = 40);

    // Run all queries, using up to worker_threads OS threads. Output is
    // assembled in query order, so results are byte-identical for any thread
    // count or batch split.
    void run(int worker_threads);

    const std::vector<QueryResult>& results() const { return results_; }
    const std::vector<Violation>& global_violations() const { return global_violations_; }
    const std::vector<Reject>& rejects() const { return rejects_; }
    const std::vector<OverviewRow>& overview() const { return overview_; }
    size_t station_count() const { return stations_.size(); }
    size_t record_count() const { return raw_records_; }
    size_t duplicate_count() const { return duplicates_; }

private:
    struct RecordCmp {
        bool operator()(const Record& a, const Record& b) const {
            if (a.sid != b.sid) return a.sid < b.sid;
            if (a.ts != b.ts) return a.ts < b.ts;
            if (a.type != b.type) return a.type < b.type;
            if (a.qty != b.qty) return a.qty < b.qty;
            return a.shift < b.shift;
        }
    };

    struct Station {
        uint32_t sid = 0;
        // Per-second cumulative balance after every canonical change that
        // affected the balance (rejects are excluded before replay).
        std::vector<int64_t> ts;
        std::vector<int64_t> balance;
        // Block-decomposed RMQ over balances[]: bmin[b] is the minimum
        // balance index inside block b, bseg a segment tree over those block
        // minima so an arbitrary block range is answered in O(log blocks).
        std::vector<uint32_t> bmin;
        std::vector<uint32_t> bseg;
        uint32_t block_base = 0;
        std::vector<Violation> viols;
        int64_t min_balance_all = 0;
        int64_t final_balance = 0;
        int64_t net_total = 0;
        uint64_t event_count = 0;
        bool ever_disabled = false;
        bool ever_zero_capacity = false;
    };

    void buildStations(std::vector<Record>& records);
    void buildBlocks(Station& st) const;
    int64_t balanceAt(const Station& st, int64_t ts) const;
    StationResult answerStation(const Station& st, int64_t lo, int64_t hi) const;
    uint32_t range_min_index(const Station& st, uint32_t l, uint32_t r) const;
    bool first_negative(const Station& st, uint32_t l, uint32_t r,
                        uint32_t& out) const;
    void buildOverview(const std::vector<uint8_t>& referenced);

    std::vector<Station> stations_;
    std::vector<Query> queries_;
    std::vector<QueryResult> results_;
    std::vector<Violation> global_violations_;
    std::vector<Reject> rejects_;
    std::vector<OverviewRow> overview_;
    size_t raw_records_ = 0;
    size_t duplicates_ = 0;
    int64_t default_capacity_ = 40;
};

} // namespace bike
