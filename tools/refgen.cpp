// Independent reference tool. It deliberately shares NO engine code: records
// are replayed with a straightforward per-station, per-second simulation, and
// the rendered report must be byte-identical to bike_dispatch output.
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

using i64 = int64_t;
using u32 = uint32_t;
constexpr i64 OPEN_END = INT64_MIN;

enum Ty { ADJ = 0, EN = 1, DIS = 2, RET = 3, BOR = 4 };

struct Rec {
    u32 sid;
    i64 ts;
    Ty ty;
    int qty;
    int shift;
};

struct Rej {
    u32 sid;
    i64 ts;
    Ty ty;
    int qty, shift;
    bool disabled;
};

struct Viol {
    u32 sid;
    i64 start, end;
};

struct Query {
    i64 lo, hi;
    std::vector<u32> sids;
};

static Ty parse_ty(const std::string& s) {
    if (s == "RETURN") return RET;
    if (s == "BORROW") return BOR;
    if (s == "ADJUST") return ADJ;
    if (s == "DISABLE") return DIS;
    return EN;
}
static const char* name_ty(Ty t) {
    static const char* n[] = {"ADJUST", "ENABLE", "DISABLE", "RETURN",
                              "BORROW"};
    return n[t];
}
static bool blank(const std::string& l) {
    for (char c : l)
        if (c != ' ' && c != '\t' && c != '\r') return c == '#';
    return true;
}
static std::vector<std::string> tok(const std::string& l) {
    std::vector<std::string> r;
    std::stringstream ss(l);
    std::string s;
    while (ss >> s) r.push_back(s);
    return r;
}

static void read_inputs(const std::string& rp, const std::string& qp,
                        std::vector<Rec>& recs, std::vector<Query>& qs,
                        i64& default_capacity) {
    std::ifstream f(rp);
    std::string line;
    while (std::getline(f, line)) {
        if (blank(line)) continue;
        auto t = tok(line);
        if (t.empty()) continue;
        if (t[0] == "META") {
            for (size_t i = 1; i + 1 < t.size(); i += 2)
                if (t[i] == "default_capacity")
                    default_capacity = std::stoll(t[i + 1]);
            continue;
        }
        size_t k = (t[0] == "RECORD" || t[0] == "R") ? 1 : 0;
        Rec r;
        r.sid = (u32)std::stoul(t[k]);
        r.ts = std::stoll(t[k + 1]);
        r.ty = parse_ty(t[k + 2]);
        r.qty = std::stoi(t[k + 3]);
        r.shift = std::stoi(t[k + 4]);
        recs.push_back(r);
    }
    std::ifstream g(qp);
    while (std::getline(g, line)) {
        if (blank(line)) continue;
        auto t = tok(line);
        if (t.empty() || (t[0] != "QUERY" && t[0] != "Q")) continue;
        Query q;
        q.lo = std::stoll(t[1]);
        q.hi = std::stoll(t[2]);
        for (size_t i = 3; i < t.size(); ++i)
            q.sids.push_back((u32)std::stoul(t[i]));
        qs.push_back(q);
    }
}

struct Sim {
    std::vector<i64> ts;
    std::vector<i64> bal;
    std::vector<Viol> viols;
    i64 min_bal = 0;
    i64 final_bal = 0;
    i64 net_total = 0;
    unsigned long long events = 0;
    bool ever_disabled = false;
    bool ever_zero = false;
};

// Fully independent replay: group by station/second, apply canonical type
// ordering, simulate state transitions and record violations.
static std::map<u32, Sim> simulate(std::vector<Rec> recs, i64 default_cap,
                                   std::vector<Rej>& rejects) {
    std::sort(recs.begin(), recs.end(), [](const Rec& a, const Rec& b) {
        if (a.sid != b.sid) return a.sid < b.sid;
        if (a.ts != b.ts) return a.ts < b.ts;
        if (a.ty != b.ty) return a.ty < b.ty;
        if (a.qty != b.qty) return a.qty < b.qty;
        return a.shift < b.shift;
    });
    recs.erase(std::unique(recs.begin(), recs.end(),
                           [](const Rec& a, const Rec& b) {
                               return a.sid == b.sid && a.ts == b.ts &&
                                      a.ty == b.ty && a.qty == b.qty &&
                                      a.shift == b.shift;
                           }),
               recs.end());

    std::map<u32, Sim> out;
    size_t pos = 0;
    std::set<u32> sids;
    for (auto& r : recs) sids.insert(r.sid);
    for (u32 sid : sids) {
        Sim sim;
        i64 cap = default_cap, balance = 0;
        bool enabled = true, viol = false;
        i64 viol_start = 0;
        sim.ever_zero = (cap == 0);
        while (pos < recs.size() && recs[pos].sid == sid) {
            i64 ts = recs[pos].ts;
            while (pos < recs.size() && recs[pos].sid == sid &&
                   recs[pos].ts == ts) {
                const Rec& r = recs[pos];
                ++sim.events;
                if (r.ty == ADJ) {
                    cap = r.qty;
                    if (cap == 0) sim.ever_zero = true;
                } else if (r.ty == EN) {
                    enabled = true;
                } else if (r.ty == DIS) {
                    enabled = false;
                    sim.ever_disabled = true;
                } else {
                    bool rej = false;
                    if (!enabled) {
                        rejects.push_back({sid, ts, r.ty, r.qty, r.shift, true});
                        rej = true;
                    } else if (cap == 0) {
                        rejects.push_back({sid, ts, r.ty, r.qty, r.shift, false});
                        sim.ever_zero = true;
                        rej = true;
                    }
                    if (!rej) {
                        i64 d = r.ty == RET ? r.qty : -r.qty;
                        balance += d;
                        sim.net_total += d;
                    }
                }
                ++pos;
            }
            bool bad = balance < 0 || balance > cap;
            if (bad && !viol) {
                viol = true;
                viol_start = ts;
            } else if (!bad && viol) {
                if (ts > viol_start)
                    sim.viols.push_back({sid, viol_start, ts});
                viol = false;
            }
            sim.min_bal = std::min(sim.min_bal, balance);
            // One cumulative-balance sample per distinct second.
            sim.ts.push_back(ts);
            sim.bal.push_back(balance);
        }
        if (viol) sim.viols.push_back({sid, viol_start, OPEN_END});
        sim.final_bal = balance;
        out.emplace(sid, std::move(sim));
    }
    return out;
}

static i64 bal_at(const Sim& s, i64 t) {
    auto it = std::upper_bound(s.ts.begin(), s.ts.end(), t);
    if (it == s.ts.begin()) return 0;
    return s.bal[(size_t)(it - s.ts.begin()) - 1];
}

struct SRes {
    u32 sid;
    i64 net, min_bal;
    bool has_neg;
    i64 neg_ts;
    std::vector<std::pair<i64, i64>> vs;
};

static SRes answer(const Sim* s, u32 sid, i64 lo, i64 hi) {
    SRes r;
    r.sid = sid;
    r.has_neg = false;
    r.neg_ts = 0;
    if (!s) {
        r.net = 0;
        r.min_bal = 0;
        return r;
    }
    i64 start_bal = bal_at(*s, lo);
    r.net = bal_at(*s, hi) - start_bal;
    r.min_bal = start_bal; // state held at the window's inclusive start
    size_t L = std::lower_bound(s->ts.begin(), s->ts.end(), lo) - s->ts.begin();
    size_t R = std::lower_bound(s->ts.begin(), s->ts.end(), hi) - s->ts.begin();
    for (size_t i = L; i < R; ++i)
        r.min_bal = std::min(r.min_bal, s->bal[i]);
    if (start_bal < 0) {
        r.has_neg = true;
        r.neg_ts = lo;
    } else {
        for (size_t i = L; i < R; ++i) {
            if (s->bal[i] < 0) {
                r.has_neg = true;
                r.neg_ts = s->ts[i];
                break;
            }
        }
    }
    for (const Viol& v : s->viols) {
        i64 a = std::max(v.start, lo);
        i64 re = v.end == OPEN_END ? hi : v.end;
        i64 b = std::min(re, hi);
        if (b > a) r.vs.emplace_back(a, b);
    }
    return r;
}

static void append_vs(std::string& out,
                      const std::vector<std::pair<i64, i64>>& vs) {
    out += "V " + std::to_string(vs.size());
    for (auto p : vs)
        out += " [" + std::to_string(p.first) + "," +
               std::to_string(p.second) + ")";
    out.push_back('\n');
}

static std::string render(size_t raw_count, size_t dup_count,
                          const std::map<u32, Sim>& sims,
                          const std::vector<Query>& queries,
                          std::vector<Rej> rejects) {
    std::string out;
    out += "BIKE_DISPATCH_REPORT\n";
    out += "META stations=" + std::to_string(sims.size()) +
           " records=" + std::to_string(raw_count) +
           " duplicates=" + std::to_string(dup_count) +
           " queries=" + std::to_string(queries.size()) + "\n";

    for (size_t qi = 0; qi < queries.size(); ++qi) {
        const Query& q = queries[qi];
        std::vector<u32> sids = q.sids;
        std::sort(sids.begin(), sids.end());
        sids.erase(std::unique(sids.begin(), sids.end()), sids.end());
        out += "QUERY " + std::to_string(qi) + " " + std::to_string(q.lo) +
               " " + std::to_string(q.hi);
        if (q.lo == q.hi) out += " ZERO_LEN";
        out.push_back('\n');
        for (u32 sid : sids) {
            auto it = sims.find(sid);
            const Sim* sp = it == sims.end() ? nullptr : &it->second;
            SRes sr = answer(sp, sid, q.lo, q.hi);
            out += "S " + std::to_string(sr.sid) +
                   " net=" + std::to_string(sr.net) +
                   " min=" + std::to_string(sr.min_bal);
            if (sr.has_neg) out += " NEG@" + std::to_string(sr.neg_ts);
            out.push_back('\n');
            append_vs(out, sr.vs);
        }
    }

    std::vector<Viol> gv;
    for (auto& kv : sims)
        for (const Viol& v : kv.second.viols) gv.push_back(v);
    std::sort(gv.begin(), gv.end(), [](const Viol& a, const Viol& b) {
        if (a.start != b.start) return a.start < b.start;
        return a.sid < b.sid;
    });
    out += "GLOBAL_VIOLATIONS\n";
    for (const Viol& v : gv) {
        out += "GV " + std::to_string(v.sid) + " " + std::to_string(v.start) +
               " [" + std::to_string(v.start) + ",";
        out += v.end == OPEN_END ? "OPEN" : std::to_string(v.end);
        out += ")\n";
    }

    std::sort(rejects.begin(), rejects.end(), [](const Rej& a, const Rej& b) {
        if (a.disabled != b.disabled) return a.disabled < b.disabled;
        if (a.sid != b.sid) return a.sid < b.sid;
        if (a.ts != b.ts) return a.ts < b.ts;
        if (a.ty != b.ty) return a.ty < b.ty;
        if (a.qty != b.qty) return a.qty < b.qty;
        return a.shift < b.shift;
    });
    out += "REVIEW_CHECKLIST\n";
    for (const Rej& r : rejects) {
        out += r.disabled ? "RC DISABLED_ACTIVITY " : "RC ZERO_CAPACITY ";
        out += std::to_string(r.sid) + " " + std::to_string(r.ts) + " " +
               name_ty(r.ty) + " qty=" + std::to_string(r.qty) +
               " shift=" + std::to_string(r.shift) +
               " conclusion=EXCLUDED_FROM_NET\n";
    }

    std::set<u32> referenced;
    for (const Query& q : queries)
        for (u32 s : q.sids) referenced.insert(s);
    out += "OVERVIEW_UNQUERIED\n";
    for (auto& kv : sims) {
        if (referenced.count(kv.first)) continue;
        const Sim& s = kv.second;
        out += "OV " + std::to_string(kv.first) +
               " events=" + std::to_string(s.events) +
               " net=" + std::to_string(s.net_total) +
               " final=" + std::to_string(s.final_bal) +
               " min=" + std::to_string(s.min_bal) +
               (s.ever_disabled ? " ever_disabled" : "") +
               (s.ever_zero ? " ever_zero_capacity" : "") + "\n";
    }
    out += "END_REPORT\n";
    return out;
}

// Synthetic generator. Edge mode concentrates all tricky conditions; scale
// mode produces large random streams for performance testing.
static void generate(const std::string& rp, const std::string& qp,
                     unsigned long long nrec, int nq, int nstations,
                     bool edge, unsigned seed, i64 span,
                     i64 default_capacity) {
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<u32> sd(1, (u32)nstations);
    std::uniform_int_distribution<int> qty(1, 5);
    std::uniform_int_distribution<int> sh(1, 3);
    std::uniform_int_distribution<int> pick(0, 99);
    std::uniform_int_distribution<i64> tsd(0, span);

    std::ofstream rf(rp);
    rf << "META default_capacity " << default_capacity << "\n";
    for (unsigned long long i = 0; i < nrec; ++i) {
        u32 sid = sd(rng);
        i64 ts = edge ? (i64)(rng() % std::max<i64>(span, 1)) : tsd(rng);
        Ty ty;
        int p = pick(rng);
        if (edge && sid % 7 == 0)
            ty = (p < 50) ? ADJ : RET; // zero-capacity candidate
        else if (edge && sid % 11 == 0)
            ty = (p < 40) ? DIS : (p < 80 ? BOR : RET);
        else
            ty = (p < 48) ? RET : (p < 94 ? BOR
                               : (p < 97 ? ADJ : (p < 99 ? DIS : EN)));
        int q = qty(rng);
        if (ty == ADJ) q = (edge && sid % 7 == 0 && rng() % 2 == 0) ? 0
                                                                    : (int)(
                                                                          rng() %
                                                                          30) +
                                                                          5;
        if (ty == DIS || ty == EN) q = 0;
        rf << sid << ' ' << ts << ' ' << name_ty(ty) << ' ' << q << ' '
           << sh(rng) << '\n';
    }

    std::ofstream qf(qp);
    for (int i = 0; i < nq; ++i) {
        i64 a = tsd(rng);
        i64 b;
        if (edge && i % 5 == 0) b = a; // zero-length
        else {
            b = a + 1 + (i64)(rng() % std::max<i64>(span / 4, 2));
            if (b > span) b = span;
            if (b < a) std::swap(a, b);
        }
        int cnt;
        if (i % 3 == 0) cnt = 1;
        else if (i % 3 == 1) cnt = nstations;
        else cnt = 1 + (int)(rng() % std::max(1, nstations / 2));
        std::set<u32> set;
        while ((int)set.size() < cnt) set.insert(sd(rng));
        qf << "QUERY " << a << ' ' << b;
        for (u32 s : set) qf << ' ' << s;
        qf << '\n';
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "subcommands:\n"
                  << "  expected <records> <queries> <out> "
                     "[default_capacity]\n"
                  << "  gen <records> <queries> <nrec> <nq> <nstations> "
                     "<edge|scale> [seed] [span] [default_capacity]\n";
        return 1;
    }
    std::string cmd = argv[1];
    if (cmd == "expected") {
        // Sentinel -1: read_inputs overwrites it with the file's META value.
        i64 dcap = argc > 5 ? std::stoll(argv[5]) : -1;
        std::vector<Rec> recs;
        std::vector<Query> qs;
        read_inputs(argv[2], argv[3], recs, qs, dcap);
        size_t raw = recs.size();
        std::vector<Rec> canon = recs;
        std::sort(canon.begin(), canon.end(), [](const Rec& a, const Rec& b) {
            if (a.sid != b.sid) return a.sid < b.sid;
            if (a.ts != b.ts) return a.ts < b.ts;
            if (a.ty != b.ty) return a.ty < b.ty;
            if (a.qty != b.qty) return a.qty < b.qty;
            return a.shift < b.shift;
        });
        size_t uniq = std::unique(canon.begin(), canon.end(),
                                  [](const Rec& a, const Rec& b) {
                                      return a.sid == b.sid && a.ts == b.ts &&
                                             a.ty == b.ty && a.qty == b.qty &&
                                             a.shift == b.shift;
                                  }) -
                      canon.begin();
        std::vector<Rej> rej;
        auto sims = simulate(std::move(recs), dcap, rej);
        std::string rep = render(raw, raw - uniq, sims, qs, std::move(rej));
        std::ofstream(argv[4], std::ios::binary).write(
            rep.data(), (std::streamsize)rep.size());
        return 0;
    }
    if (cmd == "gen") {
        unsigned long long nrec = std::stoull(argv[4]);
        int nq = std::stoi(argv[5]);
        int nst = std::stoi(argv[6]);
        bool edge = std::string(argv[7]) == "edge";
        unsigned seed = argc > 8 ? (unsigned)std::stoul(argv[8]) : 42u;
        i64 span = argc > 9 ? std::stoll(argv[9]) : 100000;
        i64 dcap = argc > 10 ? std::stoll(argv[10]) : 40;
        generate(argv[2], argv[3], nrec, nq, nst, edge, seed, span, dcap);
        return 0;
    }
    std::cerr << "unknown subcommand\n";
    return 1;
}
