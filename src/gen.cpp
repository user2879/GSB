// Corpus generator + independent oracle. Builds a notification stream and,
// using a fully independent state model, emits the expected projection,
// final state, anomalies and incomplete lists. Also injects the fault classes
// described in SPEC.md and an optional truncated tail record.
#include "json.hpp"
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>
#include <tuple>

using namespace tns;

namespace {

struct GTarget {
    bool active = false;
    std::string reason;
    std::vector<std::pair<std::string, std::string>> props;
    size_t order = 0;
};

struct GAnomaly {
    uint64_t offset;
    std::string category;
    std::string target;
};

struct GIncomplete {
    std::string target;
    uint64_t offset;
};

static std::string gEncode(const std::string& decoded);

class Engine {
public:
    Engine(std::ofstream& corpus, std::ofstream& proj,
           std::ofstream& anom)
        : corpus_(corpus), proj_(proj), anom_(anom) {}

    uint64_t size() const { return total_; }

    // Write bytes that are legal but produce no event at all (blank lines).
    void corpusBlankLine() {
        corpus_ << '\n';
        ++total_;
    }

    // ----- well-formed record builders (decoded values supplied) -----
    void full(const std::string& id, const std::string& tm,
              const std::string& ra, const std::string& dec,
              const std::string& mag,
              std::vector<std::pair<std::string, std::string>> props,
              bool escapeStyle = false) {
        stream_ += "FULL|" + id + '|' + tm + '|' + ra + '|' + dec + '|' +
                   mag + '\n';
        for (auto& kv : props) {
            stream_ += kv.first + " = " + enc(kv.second, escapeStyle) + '\n';
        }
        stream_ += "#-----\n";
        corpus_ << stream_.substr(0);
        total_ += static_cast<uint64_t>(stream_.size());
        stream_.clear();
        commitFull(id, std::move(props));
    }

    void update(const std::string& id,
                std::vector<std::pair<std::string, std::string>> props,
                bool escapeStyle = false) {
        stream_ += "UPD|" + id + "||||\n";
        for (auto& kv : props) {
            stream_ += kv.first + " = " + enc(kv.second, escapeStyle) + '\n';
        }
        stream_ += "#-----\n";
        corpus_ << stream_.substr(0);
        total_ += static_cast<uint64_t>(stream_.size());
        stream_.clear();
        commitUpdate(id, std::move(props));
    }

    // Raw-wire variants: each pair is (key, rawWireValue, decodedValue).
    // The corpus receives the raw spelling verbatim; the oracle tracks the
    // decoded value, exactly mirroring what the kernel must produce.
    void rfull(const std::string& id, const std::string& tm,
               const std::string& ra, const std::string& dec,
               const std::string& mag,
               std::vector<std::tuple<std::string, std::string,
                                      std::string>> props) {
        stream_ += "FULL|" + id + '|' + tm + '|' + ra + '|' + dec + '|' +
                   mag + '\n';
        std::vector<std::pair<std::string, std::string>> decoded;
        decoded.reserve(props.size());
        for (auto& kv : props) {
            stream_ += std::get<0>(kv) + " = " + std::get<1>(kv) + '\n';
            decoded.emplace_back(std::get<0>(kv), std::get<2>(kv));
        }
        stream_ += "#-----\n";
        corpus_ << stream_.substr(0);
        total_ += static_cast<uint64_t>(stream_.size());
        stream_.clear();
        commitFull(id, std::move(decoded));
    }

    void rupdate(const std::string& id,
                 std::vector<std::tuple<std::string, std::string,
                                        std::string>> props) {
        stream_ += "UPD|" + id + "||||\n";
        std::vector<std::pair<std::string, std::string>> decoded;
        decoded.reserve(props.size());
        for (auto& kv : props) {
            stream_ += std::get<0>(kv) + " = " + std::get<1>(kv) + '\n';
            decoded.emplace_back(std::get<0>(kv), std::get<2>(kv));
        }
        stream_ += "#-----\n";
        corpus_ << stream_.substr(0);
        total_ += static_cast<uint64_t>(stream_.size());
        stream_.clear();
        commitUpdate(id, std::move(decoded));
    }

    void revoke(const std::string& id, const std::string& reason) {
        stream_ += "REV|" + id + "||||" + reason + '\n';
        stream_ += "#-----\n";
        corpus_ << stream_.substr(0);
        total_ += static_cast<uint64_t>(stream_.size());
        stream_.clear();
        commitRevoke(id, reason);
    }

    // ----- fault injection: the raw bytes are emitted verbatim -----
    void rawRecord(const std::string& rawBlock, const std::string& category,
                   const std::string& target, bool open) {
        uint64_t start = size();
        stream_ += rawBlock;
        if (!open) stream_ += "#-----\n";
        corpus_ << stream_.substr(0);
        total_ += static_cast<uint64_t>(stream_.size());
        stream_.clear();
        anomalies_.push_back({start, category, target});
        ++anomalyCount_;
        anom_ << "{\"offset\":" << start
              << ",\"category\":" << jstr(category)
              << ",\"target\":" << jstr(target) << "}\n";
    }

    // Open a record and leave it unterminated (EOF truncation).
    void truncateFull(const std::string& id, const std::string& partial) {
        uint64_t start = size();
        stream_ += "FULL|" + id + "|2026-12-11T03:00:00Z|12h00m|+30d00|21.5\n";
        stream_ += partial; // no separator, deliberately incomplete
        corpus_ << stream_.substr(0);
        total_ += static_cast<uint64_t>(stream_.size());
        stream_.clear();
        incomplete_.push_back({id, start});
    }

    void truncateRaw(const std::string& partial) {
        uint64_t start = size();
        stream_ += partial;
        corpus_ << stream_.substr(0);
        total_ += static_cast<uint64_t>(stream_.size());
        stream_.clear();
        incomplete_.push_back({"", start});
    }

    void writeFinal(std::ofstream& out) const {
        for (const std::string& id : order_) {
            auto it = targets_.find(id);
            const GTarget& t = it->second;
            if (!t.active) continue;
            out << "{\"target\":" << jstr(id)
                << ",\"status\":\"ACTIVE\",\"props\":{";
            for (size_t i = 0; i < t.props.size(); ++i) {
                if (i) out << ',';
                out << jstr(t.props[i].first) << ':'
                    << jstr(t.props[i].second);
            }
            out << "}}\n";
        }
        for (const std::string& id : order_) {
            auto it = targets_.find(id);
            const GTarget& t = it->second;
            if (t.active) continue;
            out << "{\"target\":" << jstr(id)
                << ",\"status\":\"REVOKED\",\"reason\":" << jstr(t.reason)
                << "}\n";
        }
        out << "{\"unknown_revokes\":[";
        for (size_t i = 0; i < unknownRevokes_.size(); ++i) {
            if (i) out << ',';
            out << jstr(unknownRevokes_[i]);
        }
        out << "],\"incomplete\":[";
        for (size_t i = 0; i < incomplete_.size(); ++i) {
            if (i) out << ',';
            out << "{\"target\":" << jstr(incomplete_[i].target)
                << ",\"offset\":" << incomplete_[i].offset << "}";
        }
        out << "],\"anomaly_count\":" << anomalyCount_
            << ",\"incomplete_count\":" << incomplete_.size() << "}\n";
    }

private:
    std::ofstream& corpus_;
    std::ofstream& proj_;
    std::ofstream& anom_;
    std::string stream_;
    uint64_t total_ = 0;
    std::unordered_map<std::string, GTarget> targets_;
    std::vector<std::string> order_;
    std::vector<GAnomaly> anomalies_;
    std::vector<GIncomplete> incomplete_;
    std::vector<std::string> unknownRevokes_;
    uint64_t anomalyCount_ = 0;

    static std::string enc(const std::string& decoded, bool alt) {
        if (!alt) return gEncode(decoded); // plain UTF-8, controls escaped
        // Alternate spelling: encode all ASCII letters and common chars via
        // \uXXXX while leaving multibyte UTF-8 intact, so the same logical
        // value arrives with different escape spellings.
        std::string out;
        for (size_t i = 0; i < decoded.size();) {
            unsigned char c = static_cast<unsigned char>(decoded[i]);
            if (c == '\n' || c == '\r' || c == '\t' || c == '\\' ||
                c == '"') {
                switch (c) {
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    case '\\': out += "\\\\"; break;
                    default:   out += "\\\""; break;
                }
                ++i;
            } else if (c < 0x80 && (std::isalnum(c) || c == '.' ||
                                     c == '-' || c == ' ' || c == '_')) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
                ++i;
            } else {
                out.push_back(decoded[i]);
                ++i;
            }
        }
        return out;
    }

    void emitProj(const std::string& id, const std::string& change,
                  const std::string& key, const std::string& value) {
        proj_ << "{\"target\":" << jstr(id)
              << ",\"change\":" << jstr(change)
              << ",\"key\":" << jstr(key)
              << ",\"value\":" << jstr(value) << "}\n";
    }

    static void put(std::vector<std::pair<std::string, std::string>>& props,
                    const std::string& k, const std::string& v) {
        for (auto& kv : props) {
            if (kv.first == k) {
                kv.second = v;
                return;
            }
        }
        props.emplace_back(k, v);
    }

    void commitFull(const std::string& id,
                    std::vector<std::pair<std::string, std::string>> props) {
        auto it = targets_.find(id);
        std::string change = "NEW";
        GTarget* t = nullptr;
        if (it == targets_.end()) {
            GTarget fresh;
            fresh.order = order_.size();
            order_.push_back(id);
            auto res = targets_.emplace(id, std::move(fresh));
            t = &res.first->second;
        } else {
            t = &it->second;
            if (t->active) change = "REPLACE";
        }
        t->active = true;
        t->reason.clear();
        t->props = std::move(props);
        for (auto& kv : t->props) emitProj(id, change, kv.first, kv.second);
    }

    void commitUpdate(const std::string& id,
                      std::vector<std::pair<std::string, std::string>> props) {
        auto it = targets_.find(id);
        if (it == targets_.end() || !it->second.active) {
            emitProj(id, "UPDATE_IGNORED", "", "");
            return;
        }
        for (auto& kv : props) {
            put(it->second.props, kv.first, kv.second);
            emitProj(id, "UPDATE", kv.first, kv.second);
        }
    }

    void commitRevoke(const std::string& id, const std::string& reason) {
        auto it = targets_.find(id);
        if (it != targets_.end() && it->second.active) {
            it->second.active = false;
            it->second.reason = reason;
            emitProj(id, "REVOKE", reason, "");
        } else {
            unknownRevokes_.push_back(id);
            emitProj(id, "REVOKE_UNKNOWN", reason, "");
        }
    }
};

// ---------------------------------------------------------------------------
// Scenario construction
// ---------------------------------------------------------------------------

static void buildFunctional(Engine& e) {
    // 1. single target, normal flow with multibyte comment + escapes
    e.rfull("T-0001", "2026-12-11T20:00:01Z", "12h00m10s", "+30d00m20s",
            "21.34",
            {{"mag_r", "21.34", "21.34"},
             {"note", "晴夜\\n中文注释", "晴夜\n中文注释"},
             {"host", "NGC\\u00201023", "NGC 1023"}});
    // 2. update changes only one key; old mag must remain
    e.update("T-0001", {{"coord", "12h00m11s +30d00m21s"}});
    // 3. same value, different escape spelling -> identical decoded value
    e.rupdate("T-0001", {{"host", "\\u004e\\u0047\\u0043\\u0020\\u0031"
                              "\\u0030\\u0032\\u0033",
                              "NGC 1023"}});
    // 4. single-target-like record whose value is exactly one escape sequence
    e.rfull("T-0002", "2026-12-11T20:01:00Z", "01h02m03s", "-04d05m06s",
            "18.02", {{"flag", "\\u2605", "\u2605"}});
    // 5. empty parameter section
    e.full("T-0003", "2026-12-11T20:02:00Z", "05h00m00s", "+00d00m00s",
           "19.90", {});
    // 6. duplicate target id -> REPLACE, no extra list entry
    e.full("T-0001", "2026-12-11T20:03:00Z", "12h00m10s", "+30d00m20s",
           "21.10", {{"mag_r", "21.10"}, {"coord", "fresh"}});
    // 7. multi-key update lands each key correctly
    e.update("T-0001",
             {{"mag_r", "20.90"}, {"coord", "12h00m12s +30d00m22s"},
              {"band", "g"}});
    // 8. revoke an active target
    e.revoke("T-0002", "3");
    // 9. update after revoke must not resurrect it
    e.update("T-0002", {{"mag_r", "17.00"}});
    // 10. revoke pointing at a never-seen target
    e.revoke("GHOST-7", "1");
    // 11. full notification after revoke reactivates (NEW)
    e.full("T-0002", "2026-12-11T21:00:00Z", "01h02m03s", "-04d05m06s",
           "17.88", {{"mag_r", "17.88"}, {"revived", "yes \u4e2d\u6587"}});
    // 12. surrogate pair split conceptually (single logical value)
    e.rupdate("T-0002", {{"emoji", "\\uD83D\\uDD2D", "\U0001F52D"}});
    // 13. update to a never-seen target
    e.update("NOPE-9", {{"k", "v"}});
    // 14. blank lines between records are tolerated (no event at all).
    // A lone blank line is written straight into the corpus with no event.
    e.corpusBlankLine();
}

static void buildFaults(Engine& e) {
    // Bad escape, then a valid record proving recovery.
    e.rawRecord("FULL|BAD-1|t|r|d|m\nbad = x\\q\n", "BAD_ESCAPE", "BAD-1",
                false);
    e.full("OK-AFTER-1", "2026-12-11T22:00:00Z", "10h00m", "+10d00m",
           "20.00", {{"k", "alive"}});
    // Lone high surrogate.
    e.rawRecord("FULL|BAD-2|t|r|d|m\nlone = \\uD800 tail\n",
                "LONE_SURROGATE", "BAD-2", false);
    // Lone low surrogate.
    e.rawRecord("UPD|BAD-3||||\nlone = \\uDC00\n", "LONE_SURROGATE",
                "BAD-3", false);
    // Degenerate empty key.
    e.rawRecord("FULL|BAD-4|t|r|d|m\n = novalue\n", "BAD_KEY", "BAD-4",
                false);
    // Control character inside a key.
    e.rawRecord("FULL|BAD-5|t|r|d|m\nke\ty = v\n", "BAD_KEY", "BAD-5",
                false);
    // Missing separator: a new tag starts before the separator arrives.
    e.rawRecord("FULL|BAD-6|t|r|d|m\nk = v\n", "MISSING_SEPARATOR",
                "BAD-6", true);
    // The tag line above is the resync point; build a valid record here.
    e.full("OK-AFTER-2", "2026-12-11T22:10:00Z", "11h00m", "+11d00m",
           "19.50", {{"k", "resynced"}});
    // Unrecognised tag line.
    e.rawRecord("WEIRD|BAD-7|garbage\nk = v\n", "BAD_TAG", "BAD-7", false);
    e.full("OK-AFTER-3", "2026-12-11T22:20:00Z", "12h00m", "+12d00m",
           "18.80", {{"k", "fine"}});
}

static void buildTruncation(Engine& e) {
    // A complete record, then a half-written record at EOF (no separator).
    e.full("TAIL-OK", "2026-12-11T23:00:00Z", "09h00m", "+09d00m", "22.10",
           {{"k", "complete"}});
    e.truncateFull("TAIL-CUT", "mag_r = 23.0");
}

// Edge corpus: a single target with an entirely empty parameter section.
static void buildSingleEmpty(Engine& e) {
    e.full("ONLY-1", "2026-12-11T20:00:00Z", "00h00m01s", "+00d00m01s",
           "20.00", {});
}

// Edge corpus: parameter values that are exactly one escape sequence each,
// covering simple escapes, a single \\u escape and a surrogate pair.
static void buildSingleEscape(Engine& e) {
    e.rfull("ESC-1", "2026-12-11T20:00:00Z", "00h00m02s", "+00d00m02s",
            "20.00",
            {{"a", "\\n", "\n"},
             {"b", "\\u0041", "A"},
             {"c", "\\uD83D\\uDD2D", "\U0001F52D"}});
}

static std::string randValue(std::mt19937_64& rng, int i) {
    static const char* words[] = {"nova", "supernova", "AGN", "kilonova",
                                  "afterglow", "variable"};
    std::string v = words[i % 6];
    v += '-';
    v += std::to_string(rng() % 100000);
    if (i % 7 == 0) v += " 中文\U0001F52D";
    if (i % 11 == 0) v += "\\n\\t"; // wire spelling; decoded before tracking
    return v;
}

// Independent re-implementation of the wire decoder so the oracle always
// stores the decoded value even when the corpus spelling contains escapes.
static int gHex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void gAppendCp(uint32_t cp, std::string& out) {
    if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
    else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

static std::string gDecode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    uint32_t high = 0;
    for (size_t i = 0; i < in.size();) {
        char c = in[i];
        if (c != '\\') { out.push_back(c); ++i; continue; }
        char e = in[i + 1];
        if (e != 'u') {
            out.push_back(e == 'n' ? '\n' : e == 't' ? '\t' :
                          e == 'r' ? '\r' : e == '\\' ? '\\' : '"');
            i += 2;
            continue;
        }
        uint32_t cp = 0;
        for (int k = 0; k < 4; ++k) cp = (cp << 4) | gHex(in[i + 2 + k]);
        i += 6;
        if (cp >= 0xD800 && cp <= 0xDBFF) { high = cp; continue; }
        if (cp >= 0xDC00 && cp <= 0xDFFF) {
            cp = 0x10000 + ((high - 0xD800) << 10) + (cp - 0xDC00);
            high = 0;
        }
        gAppendCp(cp, out);
    }
    return out;
}

// Encode a decoded value into a wire-safe spelling: control characters are
// emitted as escapes, everything else (including multibyte UTF-8) is literal.
static std::string gEncode(const std::string& decoded) {
    std::string out;
    out.reserve(decoded.size());
    for (char raw : decoded) {
        unsigned char c = static_cast<unsigned char>(raw);
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:   out.push_back(raw); break;
        }
    }
    return out;
}

static void buildPerformance(Engine& e, uint64_t targetBytes,
                             unsigned seed) {
    std::mt19937_64 rng(seed);
    int idx = 0;
    int revokes = 0;
    const int pool = 2600;
    auto id = [](int n) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "PERF-%05d", n);
        return std::string(buf);
    };
    while (e.size() < targetBytes) {
        int kind = rng() % 100;
        int n = static_cast<int>(rng() % pool);
        std::string tid = id(n);
        if (kind < 45) {
            std::vector<std::pair<std::string, std::string>> props;
            int keys = 1 + static_cast<int>(rng() % 6);
            for (int kk = 0; kk < keys; ++kk) {
                char key[24];
                std::snprintf(key, sizeof(key), "attr_%02d", kk);
                props.emplace_back(key, gDecode(randValue(rng, idx++)));
            }
            bool alt = (rng() % 5 == 0);
            e.full(tid, "2026-12-11T20:00:00Z", "12h00m", "+30d00m",
                   "21.00", std::move(props), alt);
        } else if (kind < 80) {
            std::vector<std::pair<std::string, std::string>> props;
            int keys = 1 + static_cast<int>(rng() % 3);
            for (int kk = 0; kk < keys; ++kk) {
                char key[24];
                std::snprintf(key, sizeof(key), "attr_%02d",
                              static_cast<int>(rng() % 6));
                props.emplace_back(key, gDecode(randValue(rng, idx++)));
            }
            e.update(tid, std::move(props), rng() % 6 == 0);
        } else if (kind < 95) {
            e.revoke(tid, std::to_string(1 + rng() % 5));
            ++revokes;
        } else {
            // Unknown-target revoke to exercise the audit path.
            e.revoke("GHOST-" + std::to_string(rng() % 50),
                     std::to_string(1 + rng() % 5));
            ++revokes;
        }
        // Periodic, isolated fault records followed by a valid recovery.
        if (idx % 900 == 0) {
            int f = static_cast<int>(rng() % 4);
            if (f == 0) {
                e.rawRecord("FULL|FAULT|t|r|d|m\nx = a\\z\n", "BAD_ESCAPE",
                            "FAULT", false);
            } else if (f == 1) {
                e.rawRecord("UPD|FAULT||||\nx = \\uD800\n",
                            "LONE_SURROGATE", "FAULT", false);
            } else if (f == 2) {
                e.rawRecord("FULL|FAULT|t|r|d|m\n = emptykey\n", "BAD_KEY",
                            "FAULT", false);
            } else {
                e.rawRecord("FULL|FAULT|t|r|d|m\nk = v\n",
                            "MISSING_SEPARATOR", "FAULT", true);
            }
            e.full("RECOVER-" + std::to_string(idx),
                   "2026-12-11T22:00:00Z", "10h00m", "+10d00m", "20.00",
                   {{"k", "recovered"}});
        }
    }
    std::fprintf(stderr, "generator: revokes=%d size=%llu\n", revokes,
                 static_cast<unsigned long long>(e.size()));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 6) {
        std::cerr << "usage: gen <name> <corpus> <proj> <final> <anom>"
                     " [sizeMiB]\n";
        return 2;
    }
    std::string name = argv[1];
    std::ofstream corpus(argv[2], std::ios::binary);
    std::ofstream proj(argv[3], std::ios::binary);
    std::ofstream finalOut(argv[4], std::ios::binary);
    std::ofstream anom(argv[5], std::ios::binary);
    if (!corpus || !proj || !finalOut || !anom) {
        std::cerr << "cannot open outputs\n";
        return 2;
    }
    Engine e(corpus, proj, anom);
    if (name == "functional") {
        buildFunctional(e);
    } else if (name == "faults") {
        buildFaults(e);
    } else if (name == "truncation") {
        buildTruncation(e);
    } else if (name == "single_empty") {
        buildSingleEmpty(e);
    } else if (name == "single_escape") {
        buildSingleEscape(e);
    } else if (name == "perf") {
        uint64_t mib = argc >= 7 ? std::stoull(argv[6]) : 8;
        buildPerformance(e, mib * 1024ULL * 1024ULL, 20261211);
    } else if (name == "perfbig") {
        uint64_t mib = argc >= 7 ? std::stoull(argv[6]) : 16;
        buildPerformance(e, mib * 1024ULL * 1024ULL, 987654321);
    } else {
        std::cerr << "unknown scenario: " << name << '\n';
        return 2;
    }
    e.writeFinal(finalOut);
    return 0;
}
