#include "engine.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "io.h"

namespace bike {

namespace {
constexpr size_t kBlockSize = 64;
}

void Engine::load(const std::string& record_path,
                  const std::string& query_path,
                  int64_t default_capacity) {
    LoadedInputs in = load_inputs(record_path, query_path);
    // The record file's META line is the authoritative default capacity;
    // the CLI argument only seeds the pre-META value.
    default_capacity_ = in.default_capacity;
    (void)default_capacity;
    raw_records_ = in.records.size();
    queries_ = std::move(in.queries);
    buildStations(in.records);
}

void Engine::buildStations(std::vector<Record>& records) {
    // Canonical ordering makes every arrival permutation produce identical
    // state, and collapses exact duplicates wherever they arrived.
    std::sort(records.begin(), records.end(), RecordCmp());
    records.erase(std::unique(records.begin(), records.end(),
                              [](const Record& a, const Record& b) {
                                  return a.sid == b.sid && a.ts == b.ts &&
                                         a.type == b.type && a.qty == b.qty &&
                                         a.shift == b.shift;
                              }),
                  records.end());
    duplicates_ = raw_records_ - records.size();

    std::vector<uint32_t> sids;
    sids.reserve(records.size());
    for (const Record& r : records) sids.push_back(r.sid);
    std::sort(sids.begin(), sids.end());
    sids.erase(std::unique(sids.begin(), sids.end()), sids.end());

    stations_.reserve(sids.size());
    rejects_.reserve(256);

    size_t pos = 0;
    for (uint32_t sid : sids) {
        Station st;
        st.sid = sid;

        int64_t capacity = default_capacity_;
        bool enabled = true;
        int64_t balance = 0;
        bool violated = false;
        int64_t viol_start = 0;

        st.ever_disabled = false;
        st.ever_zero_capacity = (capacity == 0);
        st.min_balance_all = 0;

        auto open_violation = [&](int64_t ts) {
            if (!violated) {
                violated = true;
                viol_start = ts;
            }
        };
        auto close_violation = [&](int64_t ts) {
            if (violated) {
                if (ts > viol_start) {
                    st.viols.push_back({sid, viol_start, ts});
                }
                violated = false;
            }
        };

        while (pos < records.size() && records[pos].sid == sid) {
            size_t begin = pos;
            int64_t ts = records[pos].ts;
            while (pos < records.size() && records[pos].sid == sid &&
                   records[pos].ts == ts) {
                const Record& r = records[pos];
                ++st.event_count;
                switch (r.type) {
                case T_ADJUST:
                    capacity = r.qty;
                    if (capacity == 0) st.ever_zero_capacity = true;
                    break;
                case T_ENABLE:
                    enabled = true;
                    break;
                case T_DISABLE:
                    enabled = false;
                    st.ever_disabled = true;
                    break;
                case T_RETURN:
                case T_BORROW: {
                    bool reject = false;
                    if (!enabled) {
                        rejects_.push_back(
                            {sid, ts, r.type, r.qty, r.shift, true});
                        reject = true;
                    } else if (capacity == 0) {
                        rejects_.push_back(
                            {sid, ts, r.type, r.qty, r.shift, false});
                        st.ever_zero_capacity = true;
                        reject = true;
                    }
                    if (!reject) {
                        balance += (r.type == T_RETURN ? r.qty : -r.qty);
                        st.net_total += (r.type == T_RETURN ? r.qty : -r.qty);
                    }
                    break;
                }
                }
                ++pos;
            }
            (void)begin;

            if (balance < 0 || balance > capacity) {
                open_violation(ts);
            } else {
                close_violation(ts);
            }
            st.min_balance_all = std::min(st.min_balance_all, balance);

            // One cumulative-balance sample per distinct second, even when
            // the balance is unchanged: the timestamp itself is needed for
            // correct half-open window lookups.
            st.ts.push_back(ts);
            st.balance.push_back(balance);
        }

        if (violated) st.viols.push_back({sid, viol_start, kOpenEnd});
        st.final_balance = balance;
        buildBlocks(st);
        stations_.push_back(std::move(st));
    }

    // Station-level review lists and global violation ordering.
    global_violations_.reserve(stations_.size() * 2);
    for (const Station& st : stations_) {
        for (const Violation& v : st.viols) global_violations_.push_back(v);
    }
    std::sort(global_violations_.begin(), global_violations_.end(),
              [](const Violation& a, const Violation& b) {
                  if (a.start != b.start) return a.start < b.start;
                  return a.sid < b.sid;
              });
    std::sort(rejects_.begin(), rejects_.end(),
              [](const Reject& a, const Reject& b) {
                  if (a.disabled != b.disabled) return a.disabled < b.disabled;
                  if (a.sid != b.sid) return a.sid < b.sid;
                  if (a.ts != b.ts) return a.ts < b.ts;
                  if (a.type != b.type) return a.type < b.type;
                  if (a.qty != b.qty) return a.qty < b.qty;
                  return a.shift < b.shift;
              });

    std::unordered_set<uint32_t> referenced;
    referenced.reserve(queries_.size() * 4 + 1);
    for (Query& q : queries_) {
        std::sort(q.sids.begin(), q.sids.end());
        q.sids.erase(std::unique(q.sids.begin(), q.sids.end()), q.sids.end());
        for (uint32_t sid : q.sids) referenced.insert(sid);
    }

    std::vector<uint8_t> ref_flags(stations_.size(), 0);
    for (size_t i = 0; i < stations_.size(); ++i) {
        ref_flags[i] = referenced.count(stations_[i].sid) ? 1 : 0;
    }
    buildOverview(ref_flags);
}

void Engine::buildBlocks(Station& st) const {
    size_t n = st.balance.size();
    size_t blocks = (n + kBlockSize - 1) / kBlockSize;
    st.bmin.assign(blocks, 0);
    for (size_t b = 0; b < blocks; ++b) {
        size_t lo = b * kBlockSize;
        size_t hi = std::min(n, lo + kBlockSize);
        uint32_t best = static_cast<uint32_t>(lo);
        for (size_t i = lo + 1; i < hi; ++i) {
            if (st.balance[i] < st.balance[best])
                best = static_cast<uint32_t>(i);
        }
        st.bmin[b] = best;
    }
    uint32_t base = 1;
    while (base < std::max<size_t>(blocks, 1)) base <<= 1;
    st.block_base = base;
    st.bseg.assign(static_cast<size_t>(base) * 2,
                   static_cast<uint32_t>(n)); // n is an out-of-range sentinel
    for (uint32_t b = 0; b < blocks; ++b) st.bseg[base + b] = st.bmin[b];
    auto better = [&](uint32_t a, uint32_t b) {
        if (a >= n) return b;
        if (b >= n) return a;
        if (st.balance[a] != st.balance[b])
            return st.balance[a] < st.balance[b] ? a : b;
        return a < b ? a : b;
    };
    for (uint32_t p = base - 1; p >= 1; --p) {
        st.bseg[p] = better(st.bseg[p * 2], st.bseg[p * 2 + 1]);
        if (p == 1) break;
    }
}

int64_t Engine::balanceAt(const Station& st, int64_t t) const {
    auto it = std::upper_bound(st.ts.begin(), st.ts.end(), t);
    if (it == st.ts.begin()) return 0;
    return st.balance[static_cast<size_t>(it - st.ts.begin()) - 1];
}

uint32_t Engine::range_min_index(const Station& st, uint32_t l,
                                uint32_t r) const {
    // Inclusive minimum index over [l, r]. Partial boundary blocks are scanned
    // directly; fully covered middle blocks use their block-min segment tree.
    uint32_t best = l;
    auto consider = [&](uint32_t idx) {
        if (idx >= st.balance.size()) return;
        if (st.balance[idx] < st.balance[best] ||
            (st.balance[idx] == st.balance[best] && idx < best))
            best = idx;
    };
    size_t bl = l / kBlockSize;
    size_t br = r / kBlockSize;
    if (bl == br) {
        for (uint32_t i = l; i <= r; ++i) consider(i);
        return best;
    }
    for (uint32_t i = l; i < (bl + 1) * kBlockSize; ++i) consider(i);
    for (uint32_t i = br * kBlockSize; i <= r; ++i) consider(i);
    // Block segment tree over inclusive block range [bl+1, br-1].
    uint32_t L = st.block_base + static_cast<uint32_t>(bl + 1);
    uint32_t R = st.block_base + static_cast<uint32_t>(br - 1);
    while (L <= R) {
        if (L & 1) consider(st.bseg[L++]);
        if (!(R & 1)) consider(st.bseg[R--]);
        L >>= 1;
        R >>= 1;
    }
    return best;
}

bool Engine::first_negative(const Station& st, uint32_t l, uint32_t r,
                            uint32_t& out) const {
    // Leftmost index in [l, r] with a negative balance. Boundary blocks are
    // scanned; a full block is skipped entirely when its minimum is >= 0.
    size_t bl = l / kBlockSize;
    size_t br = r / kBlockSize;
    auto scan = [&](uint32_t a, uint32_t b) -> bool {
        for (uint32_t i = a; i <= b; ++i)
            if (st.balance[i] < 0) {
                out = i;
                return true;
            }
        return false;
    };
    if (bl == br) return scan(l, r);
    if (scan(l, static_cast<uint32_t>((bl + 1) * kBlockSize - 1)))
        return true;
    for (size_t b = bl + 1; b < br; ++b) {
        uint32_t mn = st.bmin[b];
        if (mn < st.balance.size() && st.balance[mn] < 0) {
            uint32_t a = static_cast<uint32_t>(b * kBlockSize);
            uint32_t bb = std::min<uint32_t>(
                static_cast<uint32_t>(st.balance.size()) - 1,
                static_cast<uint32_t>((b + 1) * kBlockSize - 1));
            if (scan(a, bb)) return true;
        }
    }
    return scan(static_cast<uint32_t>(br * kBlockSize), r);
}

StationResult Engine::answerStation(const Station& st, int64_t lo,
                                    int64_t hi) const {
    StationResult res;
    res.sid = st.sid;
    res.has_negative = false;
    res.first_negative_ts = 0;

    int64_t start_bal = balanceAt(st, lo);
    int64_t end_bal = balanceAt(st, hi);
    res.net = end_bal - start_bal;
    res.min_balance = start_bal;

    size_t left = static_cast<size_t>(
        std::lower_bound(st.ts.begin(), st.ts.end(), lo) - st.ts.begin());
    size_t right = static_cast<size_t>(
        std::lower_bound(st.ts.begin(), st.ts.end(), hi) - st.ts.begin());
    // Window change points are indices [left, right).
    if (left < right) {
        uint32_t best = range_min_index(
            st, static_cast<uint32_t>(left),
            static_cast<uint32_t>(right - 1));
        res.min_balance = std::min(res.min_balance, st.balance[best]);
    }

    if (start_bal < 0) {
        res.has_negative = true;
        res.first_negative_ts = lo;
    } else if (left < right) {
        uint32_t out = 0;
        if (first_negative(st, static_cast<uint32_t>(left),
                           static_cast<uint32_t>(right - 1), out)) {
            res.has_negative = true;
            res.first_negative_ts = st.ts[out];
        }
    }

    for (const Violation& v : st.viols) {
        int64_t s = std::max(v.start, lo);
        int64_t raw_end = (v.end == kOpenEnd ? hi : v.end);
        int64_t e = std::min(raw_end, hi);
        if (e > s) res.violations.emplace_back(s, e);
    }
    return res;
}

void Engine::buildOverview(const std::vector<uint8_t>& referenced) {
    overview_.clear();
    for (size_t i = 0; i < stations_.size(); ++i) {
        const Station& st = stations_[i];
        if (referenced[i]) continue;
        OverviewRow row;
        row.sid = st.sid;
        row.net_total = st.net_total;
        row.final_balance = st.final_balance;
        row.min_balance = st.min_balance_all;
        row.event_count = st.event_count;
        row.ever_disabled = st.ever_disabled;
        row.ever_zero_capacity = st.ever_zero_capacity;
        row.referenced_by_query = false;
        overview_.push_back(row);
    }
}

void Engine::run(int worker_threads) {
    results_.resize(queries_.size());

    std::unordered_map<uint32_t, size_t> index;
    index.reserve(stations_.size() * 2 + 1);
    for (size_t i = 0; i < stations_.size(); ++i) index[stations_[i].sid] = i;

    auto process = [&](size_t qi) {
        const Query& q = queries_[qi];
        QueryResult& out = results_[qi];
        out.index = qi;
        out.lo = q.lo;
        out.hi = q.hi;
        out.zero_length = (q.lo == q.hi);
        out.stations.reserve(q.sids.size());
        for (uint32_t sid : q.sids) {
            auto it = index.find(sid);
            if (it == index.end()) {
                StationResult empty;
                empty.sid = sid;
                empty.net = 0;
                empty.min_balance = 0;
                empty.has_negative = false;
                empty.first_negative_ts = 0;
                out.stations.push_back(std::move(empty));
            } else {
                out.stations.push_back(
                    answerStation(stations_[it->second], q.lo, q.hi));
            }
        }
    };

    int threads = std::max(1, worker_threads);
    if (threads == 1 || queries_.size() <= 1) {
        for (size_t i = 0; i < queries_.size(); ++i) process(i);
        return;
    }
    threads = std::min<int>(threads, static_cast<int>(queries_.size()));
    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(threads));
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            for (;;) {
                size_t qi = next.fetch_add(1);
                if (qi >= queries_.size()) break;
                process(qi);
            }
        });
    }
    for (std::thread& th : pool) th.join();
}

} // namespace bike
