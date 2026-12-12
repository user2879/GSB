#include "io.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace bike {

Type parse_type(const std::string& token) {
    if (token == "RETURN") return T_RETURN;
    if (token == "BORROW") return T_BORROW;
    if (token == "ADJUST") return T_ADJUST;
    if (token == "DISABLE") return T_DISABLE;
    if (token == "ENABLE") return T_ENABLE;
    throw std::runtime_error("unknown record type: " + token);
}

const char* type_name(Type t) {
    switch (t) {
    case T_RETURN: return "RETURN";
    case T_BORROW: return "BORROW";
    case T_ADJUST: return "ADJUST";
    case T_DISABLE: return "DISABLE";
    case T_ENABLE: return "ENABLE";
    }
    return "?";
}

bool is_blank_or_comment(const std::string& line) {
    for (char c : line) {
        if (c == ' ' || c == '\t' || c == '\r') continue;
        return c == '#';
    }
    return true;
}

std::string trim_line(const std::string& line) {
    size_t a = 0;
    while (a < line.size() && (line[a] == ' ' || line[a] == '\t')) ++a;
    size_t b = line.size();
    while (b > a && (line[b - 1] == ' ' || line[b - 1] == '\t' ||
                     line[b - 1] == '\r'))
        --b;
    return line.substr(a, b - a);
}

namespace {

std::vector<std::string> tokenize(const std::string& line) {
    std::vector<std::string> out;
    std::stringstream ss(line);
    std::string tok;
    while (ss >> tok) out.push_back(tok);
    return out;
}

} // namespace

LoadedInputs load_inputs(const std::string& record_path,
                         const std::string& query_path) {
    LoadedInputs loaded;
    int64_t default_capacity = 40;

    {
        std::ifstream f(record_path);
        if (!f) throw std::runtime_error("cannot open " + record_path);
        std::string line;
        while (std::getline(f, line)) {
            if (is_blank_or_comment(line)) continue;
            std::string s = trim_line(line);
            std::vector<std::string> t = tokenize(s);
            if (t.empty()) continue;
            if (t[0] == "META") {
                for (size_t i = 1; i + 1 < t.size(); i += 2) {
                    if (t[i] == "default_capacity")
                        default_capacity = std::stoll(t[i + 1]);
                }
                continue;
            }
            if (t[0] == "RECORD" || t[0] == "R") {
                // RECORD sid ts type qty shift
                Record r;
                r.sid = static_cast<uint32_t>(std::stoul(t[1]));
                r.ts = std::stoll(t[2]);
                r.type = parse_type(t[3]);
                r.qty = std::stoi(t[4]);
                r.shift = std::stoi(t[5]);
                loaded.records.push_back(r);
            } else {
                Record r;
                r.sid = static_cast<uint32_t>(std::stoul(t[0]));
                r.ts = std::stoll(t[1]);
                r.type = parse_type(t[2]);
                r.qty = std::stoi(t[3]);
                r.shift = std::stoi(t[4]);
                loaded.records.push_back(r);
            }
        }
    }
    loaded.default_capacity = default_capacity;

    {
        std::ifstream f(query_path);
        if (!f) throw std::runtime_error("cannot open " + query_path);
        std::string line;
        while (std::getline(f, line)) {
            if (is_blank_or_comment(line)) continue;
            std::string s = trim_line(line);
            std::vector<std::string> t = tokenize(s);
            if (t.empty()) continue;
            if (t[0] == "QUERY" || t[0] == "Q") {
                if (t.size() < 4)
                    throw std::runtime_error("bad query line: " + s);
                Query q;
                q.lo = std::stoll(t[1]);
                q.hi = std::stoll(t[2]);
                for (size_t i = 3; i < t.size(); ++i)
                    q.sids.push_back(
                        static_cast<uint32_t>(std::stoul(t[i])));
                loaded.queries.push_back(std::move(q));
            }
        }
    }
    return loaded;
}

namespace {

template <class Sink>
void append_violations(Sink& out,
                       const std::vector<std::pair<int64_t, int64_t>>& vs) {
    out << "V " << vs.size();
    for (auto p : vs)
        out << " [" << p.first << "," << p.second << ")";
    out << "\n";
}

template <class Sink>
void build_report(const Engine& engine, Sink& out) {
    out << "BIKE_DISPATCH_REPORT\n";
    out << "META stations=" << engine.station_count()
        << " records=" << engine.record_count()
        << " duplicates=" << engine.duplicate_count()
        << " queries=" << engine.results().size() << "\n";

    // Deterministic per-query section in query order.
    for (const QueryResult& qr : engine.results()) {
        out << "QUERY " << qr.index << " " << qr.lo << " " << qr.hi;
        if (qr.zero_length) out << " ZERO_LEN";
        out << "\n";
        for (const StationResult& sr : qr.stations) {
            out << "S " << sr.sid << " net=" << sr.net
                << " min=" << sr.min_balance;
            if (sr.has_negative) out << " NEG@" << sr.first_negative_ts;
            out << "\n";
            append_violations(out, sr.violations);
        }
    }

    // Global capacity-violation list: start time, then station id.
    out << "GLOBAL_VIOLATIONS\n";
    for (const Violation& v : engine.global_violations()) {
        out << "GV " << v.sid << " " << v.start << " [" << v.start << ",";
        if (v.end == kOpenEnd) out << "OPEN";
        else out << v.end;
        out << ")\n";
    }

    // Review checklist with the two mandatory, distinguishable categories.
    out << "REVIEW_CHECKLIST\n";
    for (const Reject& r : engine.rejects()) {
        out << (r.disabled ? "RC DISABLED_ACTIVITY " : "RC ZERO_CAPACITY ");
        out << r.sid << " " << r.ts << " " << type_name(r.type)
            << " qty=" << r.qty << " shift=" << r.shift
            << " conclusion=EXCLUDED_FROM_NET\n";
    }

    out << "OVERVIEW_UNQUERIED\n";
    for (const OverviewRow& row : engine.overview()) {
        out << "OV " << row.sid << " events=" << row.event_count
            << " net=" << row.net_total << " final=" << row.final_balance
            << " min=" << row.min_balance;
        if (row.ever_disabled) out << " ever_disabled";
        if (row.ever_zero_capacity) out << " ever_zero_capacity";
        out << "\n";
    }
    out << "END_REPORT\n";
}

} // namespace

void write_report(const Engine& engine, std::ostream& out) {
    build_report(engine, out);
}

struct StringSink {
    std::string& s;
    StringSink& operator<<(const char* v) { s += v; return *this; }
    StringSink& operator<<(const std::string& v) { s += v; return *this; }
    StringSink& operator<<(char v) { s.push_back(v); return *this; }
    StringSink& operator<<(int64_t v) { s += std::to_string(v); return *this; }
    StringSink& operator<<(uint64_t v) { s += std::to_string(v); return *this; }
    StringSink& operator<<(int v) { s += std::to_string(v); return *this; }
    StringSink& operator<<(uint32_t v) { s += std::to_string(v); return *this; }
    StringSink& operator<<(bool v) { s += (v ? "1" : "0"); return *this; }
};

std::string render_report(const Engine& engine) {
    std::string out;
    out.reserve(1u << 16);
    StringSink sink{out};
    build_report(engine, sink);
    return out;
}

VerifyStats verify_report(const std::string& rendered,
                          const std::string& expected_path) {
    std::vector<std::string> got;
    {
        std::stringstream ss(rendered);
        std::string line;
        while (std::getline(ss, line)) got.push_back(line);
    }
    std::vector<std::string> want;
    {
        std::ifstream f(expected_path);
        if (!f) throw std::runtime_error("cannot open " + expected_path);
        std::string line;
        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            want.push_back(line);
        }
    }

    VerifyStats st;
    size_t n = std::max(got.size(), want.size());
    for (size_t i = 0; i < n; ++i) {
        std::string a = i < got.size() ? got[i] : "<missing>";
        std::string b = i < want.size() ? want[i] : "<missing>";
        if (a != b) ++st.mismatch_lines;
    }
    st.checked_lines = want.size();

    // Query-level mismatch accounting: a query mismatches if any of its
    // header/station lines differ.
    auto split_queries = [](const std::vector<std::string>& lines,
                            std::vector<std::pair<size_t, size_t>>& spans) {
        size_t start = 0;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].rfind("QUERY ", 0) == 0) {
                if (i > start) spans.emplace_back(start, i);
                start = i;
            }
        }
        if (start < lines.size()) spans.emplace_back(start, lines.size());
    };
    std::vector<std::pair<size_t, size_t>> gspan, wspan;
    split_queries(got, gspan);
    split_queries(want, wspan);
    st.checked_queries = wspan.size();
    for (size_t i = 0; i < std::max(gspan.size(), wspan.size()); ++i) {
        if (i >= gspan.size() || i >= wspan.size()) {
            ++st.mismatch_queries;
            continue;
        }
        bool same = gspan[i].second - gspan[i].first ==
                        wspan[i].second - wspan[i].first &&
                    std::equal(got.begin() + gspan[i].first,
                               got.begin() + gspan[i].second,
                               want.begin() + wspan[i].first);
        if (!same) ++st.mismatch_queries;
    }
    return st;
}

} // namespace bike
