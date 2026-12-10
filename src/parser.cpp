#include "parser.hpp"
#include <cstring>
#include <algorithm>

namespace tns {

int Parser::hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void Parser::appendCodePoint(uint32_t cp, std::string& out) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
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

bool Parser::decodeValue(std::string_view in, std::string& out,
                         std::string& category) {
    // Fast path: the overwhelming majority of values contain no backslash.
    // Detect that in one scan and reference them verbatim (multibyte UTF-8
    // passes through unchanged), skipping the per-character state machine.
    if (in.find('\\') == std::string_view::npos) {
        out.assign(in.data(), in.size());
        return true;
    }
    out.clear();
    out.reserve(in.size());
    size_t i = 0;
    uint32_t highSurrogate = 0; // pending high surrogate, 0 if none
    auto fail = [&](const char* cat) {
        category = cat;
        return false;
    };
    while (i < in.size()) {
        char c = in[i];
        if (c != '\\') {
            if (highSurrogate) return fail("LONE_SURROGATE");
            out.push_back(c);
            ++i;
            continue;
        }
        // backslash escape; need at least one more char
        if (i + 1 >= in.size()) return fail("BAD_ESCAPE");
        char e = in[i + 1];
        if (e != 'u') {
            if (highSurrogate) return fail("LONE_SURROGATE");
            switch (e) {
                case '\\': out.push_back('\\'); break;
                case '"':  out.push_back('"');  break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                default:   return fail("BAD_ESCAPE");
            }
            i += 2;
            continue;
        }
        // \uXXXX: need 4 hex digits (positions i+2 .. i+5 => size >= i+6)
        if (i + 6 > in.size()) return fail("BAD_ESCAPE");
        uint32_t cp = 0;
        for (int k = 0; k < 4; ++k) {
            int h = hexVal(in[i + 2 + k]);
            if (h < 0) return fail("BAD_ESCAPE");
            cp = (cp << 4) | static_cast<uint32_t>(h);
        }
        i += 6;
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (highSurrogate) return fail("LONE_SURROGATE");
            highSurrogate = cp;
            continue;
        }
        if (cp >= 0xDC00 && cp <= 0xDFFF) {
            if (!highSurrogate) return fail("LONE_SURROGATE");
            uint32_t combined = 0x10000 +
                ((highSurrogate - 0xD800) << 10) + (cp - 0xDC00);
            appendCodePoint(combined, out);
            highSurrogate = 0;
            continue;
        }
        if (highSurrogate) return fail("LONE_SURROGATE");
        appendCodePoint(cp, out);
    }
    if (highSurrogate) return fail("LONE_SURROGATE");
    return true;
}

void Parser::feed(const char* data, size_t n) {
    counters_.bytes += n;
    // Batch path: scan for LF inside the incoming block and split only there.
    // Byte-for-byte equivalent to feeding one byte at a time, but avoids
    // per-byte push_back / call overhead on large burst chunks.
    if (n == 1) {
        // Hot path for byte-at-a-time delivery: avoid memchr overhead.
        if (data[0] == '\n') {
            scratchLine_.swap(lineBuf_);
            handleLine(scratchLine_);
            lineBuf_.clear();
            scratchLine_.clear();
            lineStart_ = totalBytes_ + 1;
        } else {
            lineBuf_.push_back(data[0]);
        }
        totalBytes_ += 1;
        return;
    }
    const char* p = data;
    const char* end = data + n;
    const char* blockStart = data;
    while (p < end) {
        const char* nl = static_cast<const char*>(
            std::memchr(p, '\n', static_cast<size_t>(end - p)));
        if (!nl) {
            lineBuf_.append(p, static_cast<size_t>(end - p));
            break;
        }
        lineBuf_.append(p, static_cast<size_t>(nl - p));
        scratchLine_.swap(lineBuf_);
        // Handle while lineStart_ still points at this line's first byte.
        handleLine(scratchLine_);
        lineBuf_.clear();
        scratchLine_.clear();
        // Absolute offset of the byte right after this LF.
        lineStart_ = totalBytes_ +
                      static_cast<uint64_t>(nl - blockStart) + 1;
        p = nl + 1;
    }
    totalBytes_ += n;
}

void Parser::finish() {
    // Any bytes without a trailing LF belong to an unfinished line.
    if (!lineBuf_.empty() || inRecord_) {
        std::string target = inRecord_ ? rec_.target : std::string();
        incomplete_.push_back({target, inRecord_ ? recStart_ : lineStart_});
        counters_.incomplete_count =
            static_cast<uint64_t>(incomplete_.size());
        lineBuf_.clear();
        inRecord_ = false;
        dead_ = false;
        stage_ = Stage::Idle;
        resetRecord();
    }
}

bool Parser::isSeparator(std::string_view line) const {
    return line == "#-----";
}

bool Parser::isBlank(std::string_view line) {
    for (char c : line) {
        if (c != ' ' && c != '\t' && c != '\r') return false;
    }
    return true;
}

bool Parser::isTagLine(std::string_view line) {
    auto bar = line.find('|');
    if (bar == std::string_view::npos) return false;
    std::string_view tag = line.substr(0, bar);
    return tag == "FULL" || tag == "UPD" || tag == "REV";
}

void Parser::handleLine(const std::string& line) {
    std::string_view view(line);
    // Tolerate a trailing CR from CRLF-ish input.
    if (!view.empty() && view.back() == '\r') view.remove_suffix(1);

    if (isSeparator(view)) {
        if (inRecord_) {
            terminateRecord();
        }
        return;
    }
    if (isBlank(view)) {
        return; // blank lines between/around records are harmless
    }
    if (isTagLine(view)) {
        if (inRecord_) {
            // Previous block never received its separator.
            emitAnomaly(recStart_, "MISSING_SEPARATOR", rec_.target);
            inRecord_ = false;
            dead_ = false;
        }
        startRecord(view, lineStart_);
        return;
    }
    // Non-tag, non-separator line.
    if (!inRecord_) {
        // Best-effort target extraction for the audit record; a malformed
        // tag line still carries a pipe-delimited identifier when present.
        std::string ident;
        size_t first = view.find('|');
        if (first != std::string_view::npos) {
            size_t second = view.find('|', first + 1);
            ident = std::string(view.substr(
                first + 1, second == std::string_view::npos
                               ? std::string_view::npos
                               : second - first - 1));
        }
        emitAnomaly(lineStart_, "BAD_TAG", ident);
        // Enter a dead pseudo-record so following lines are swallowed until a
        // real tag line or separator resynchronises the stream.
        inRecord_ = true;
        dead_ = true;
        recStart_ = lineStart_;
        resetRecord();
        rec_.target = ident;
        return;
    }
    if (dead_) return; // keep swallowing a malformed block
    paramLine(view);
}

void Parser::resetRecord() {
    // Reuse one persistent record: clearing retains each string's capacity,
    // so steady-state parsing performs no per-record malloc/free. Cost is
    // proportional to the field count rather than allocation count.
    rec_.tag.clear();
    rec_.target.clear();
    rec_.time.clear();
    rec_.ra.clear();
    rec_.dec.clear();
    rec_.mag.clear();
    rec_.badCategory.clear();
    rec_.params.clear();
    rec_.bad = false;
}

void Parser::startRecord(std::string_view line, uint64_t off) {
    inRecord_ = true;
    dead_ = false;
    recStart_ = off;
    resetRecord();
    // Zero-copy field parse: keep pointers into the line buffer.
    std::string_view f[6];
    size_t field = 0;
    size_t segStart = 0;
    for (size_t i = 0; i <= line.size(); ++i) {
        if (i == line.size() || line[i] == '|') {
            if (field >= 6) { field = 7; break; }
            f[field++] = std::string_view(line.data() + segStart, i - segStart);
            segStart = i + 1;
        }
    }
    if (field != 6) {
        markBad("BAD_TAG");
        return;
    }
    rec_.tag.assign(f[0].data(), f[0].size());
    rec_.target.assign(f[1].data(), f[1].size());
    rec_.time.assign(f[2].data(), f[2].size());
    rec_.ra.assign(f[3].data(), f[3].size());
    rec_.dec.assign(f[4].data(), f[4].size());
    rec_.mag.assign(f[5].data(), f[5].size());
    if (rec_.target.empty()) {
        markBad("BAD_TAG");
        return;
    }
    if (rec_.tag == "FULL") {
        if (rec_.time.empty() || rec_.ra.empty() ||
            rec_.dec.empty() || rec_.mag.empty()) {
            markBad("BAD_TAG");
            return;
        }
        stage_ = Stage::Params;
    } else if (rec_.tag == "UPD") {
        stage_ = Stage::Params;
    } else { // REV
        if (!rec_.time.empty() || !rec_.ra.empty() ||
            !rec_.dec.empty() || rec_.mag.empty()) {
            markBad("BAD_TAG");
        }
        stage_ = Stage::Params;
    }
}

void Parser::markBad(const std::string& category) {
    dead_ = true;
    rec_.bad = true;
    rec_.badCategory = category;
}

void Parser::paramLine(std::string_view line) {
    size_t eq = line.find(" = ");
    if (eq == std::string::npos) {
        markBad("BAD_KEY");
        return;
    }
    std::string_view keyView(line.data(), eq);
    std::string_view rawView(line.data() + eq + 3,
                             line.size() - eq - 3);
    if (keyView.empty()) {
        markBad("BAD_KEY");
        return;
    }
    for (char c : keyView) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20) {
            markBad("BAD_KEY");
            return;
        }
    }
    decodeBuf_.clear();
    decodeCat_.clear();
    if (!decodeValue(rawView, decodeBuf_, decodeCat_)) {
        markBad(decodeCat_);
        return;
    }
    rec_.params.emplace_back(std::string(keyView), std::move(decodeBuf_));
    decodeBuf_.clear();
}

void Parser::terminateRecord() {
    if (!dead_) {
        commitRecord();
    } else if (rec_.bad) {
        // BAD_TAG / BAD_KEY / BAD_ESCAPE / LONE_SURROGATE: report once here.
        emitAnomaly(recStart_, rec_.badCategory, rec_.target);
    }
    // A dead pseudo-record from a stray non-tag line (category already emitted
    // when the line was read) simply ends here without another event.
    inRecord_ = false;
    dead_ = false;
    stage_ = Stage::Idle;
    resetRecord();
}

void Parser::emitAnomaly(uint64_t off, const std::string& category,
                         const std::string& target) {
    anomalies_.push_back({off, category, target});
    counters_.anomaly_count = static_cast<uint64_t>(anomalies_.size());
    if (anom_) {
        *anom_ << "{\"offset\":" << off << ",\"category\":";
        writeJStr(*anom_, category);
        *anom_ << ",\"target\":";
        writeJStr(*anom_, target);
        *anom_ << "}\n";
    }
}

void Parser::emitProjection(const std::string& target,
                            const std::string& change,
                            const std::string& key,
                            const std::string& value) {
    ++counters_.projection_events;
    if (proj_) {
        *proj_ << "{\"target\":";
        writeJStr(*proj_, target);
        *proj_ << ",\"change\":";
        writeJStr(*proj_, change);
        *proj_ << ",\"key\":";
        writeJStr(*proj_, key);
        *proj_ << ",\"value\":";
        writeJStr(*proj_, value);
        *proj_ << "}\n";
    }
}

Target* Parser::findTarget(const std::string& id) {
    auto it = targets_.find(id);
    if (it == targets_.end()) return nullptr;
    return &it->second;
}

void Parser::putProp(Target& t, const std::string& k,
                     const std::string& v) {
    for (auto& kv : t.props) {
        if (kv.first == k) {
            kv.second = v;
            return;
        }
    }
    t.props.emplace_back(k, v);
}

void Parser::commitRecord() {
    if (rec_.tag == "FULL") {
        Target* t = findTarget(rec_.target);
        std::string change = "NEW";
        if (!t) {
            Target fresh;
            fresh.order = order_.size();
            order_.push_back(rec_.target);
            auto res = targets_.emplace(rec_.target, std::move(fresh));
            t = &res.first->second;
        } else if (t->active) {
            change = "REPLACE";
        } // revoked -> reactivation, still reported as NEW
        t->active = true;
        t->reason.clear();
        t->props.clear();
        t->props.reserve(rec_.params.size());
        for (auto& kv : rec_.params) {
            t->props.push_back(std::move(kv));
        }
        for (auto& kv : t->props) {
            emitProjection(rec_.target, change, kv.first, kv.second);
        }
        return;
    }
    if (rec_.tag == "UPD") {
        Target* t = findTarget(rec_.target);
        if (!t || !t->active) {
            emitProjection(rec_.target, "UPDATE_IGNORED",
                           std::string(), std::string());
            return;
        }
        for (auto& kv : rec_.params) {
            putProp(*t, kv.first, kv.second);
            emitProjection(rec_.target, "UPDATE", kv.first, kv.second);
        }
        return;
    }
    // REV: reason code is carried in the magnitude slot.
    Target* t = findTarget(rec_.target);
    if (t && t->active) {
        t->active = false;
        t->reason = rec_.mag;
        emitProjection(rec_.target, "REVOKE", rec_.mag, std::string());
    } else {
        unknownRevokes_.push_back(rec_.target);
        emitProjection(rec_.target, "REVOKE_UNKNOWN", rec_.mag,
                       std::string());
    }
}

void Parser::writeFinal(std::ostream& out) const {
    for (const std::string& id : order_) {
        auto it = targets_.find(id);
        const Target& t = it->second;
        if (!t.active) continue;
        out << "{\"target\":";
        writeJStr(out, id);
        out << ",\"status\":\"ACTIVE\",\"props\":{";
        for (size_t i = 0; i < t.props.size(); ++i) {
            if (i) out << ',';
            writeJStr(out, t.props[i].first);
            out << ':';
            writeJStr(out, t.props[i].second);
        }
        out << "}}\n";
    }
    for (const std::string& id : order_) {
        auto it = targets_.find(id);
        const Target& t = it->second;
        if (t.active) continue;
        out << "{\"target\":";
        writeJStr(out, id);
        out << ",\"status\":\"REVOKED\",\"reason\":";
        writeJStr(out, t.reason);
        out << "}\n";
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
    out << "],\"anomaly_count\":" << counters_.anomaly_count
        << ",\"incomplete_count\":" << counters_.incomplete_count << "}\n";
}

} // namespace tns
