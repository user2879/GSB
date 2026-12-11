#include "delivery/parser.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace delivery {
namespace {

void writeBytesJsonEscaped(std::ostream& out, std::string_view s) {
    constexpr char kHex[] = "0123456789abcdef";
    for (unsigned char c : s) {
        switch (c) {
        case '"': out.write("\\\"", 2); break;
        case '\\': out.write("\\\\", 2); break;
        case '\b': out.write("\\b", 2); break;
        case '\f': out.write("\\f", 2); break;
        case '\n': out.write("\\n", 2); break;
        case '\r': out.write("\\r", 2); break;
        case '\t': out.write("\\t", 2); break;
        default:
            if (c < 0x20) {
                char buf[6] = {'\\', 'u', '0', '0', kHex[c >> 4],
                               kHex[c & 0xF]};
                out.write(buf, 6);
            } else {
                out.put(static_cast<char>(c));
            }
        }
    }
}

} // namespace

Parser::Parser(std::ostream* deliveries, std::ostream* errors,
               ParserOptions options)
    : deliveries_(deliveries),
      errors_(errors),
      options_(options),
      raw_(options.spoolMemoryBytes),
      params_(options.spoolMemoryBytes),
      entries_(options.spoolMemoryBytes),
      statuses_(options.spoolMemoryBytes) {
    lineBuf_.reserve(4096);
    blockPath_.reserve(16);
    blockHasChild_.reserve(16);
    files_.reserve(1024);
}

void Parser::beginFile(std::string name, uint64_t size, uint64_t logicalStart) {
    files_.push_back(FileRange{std::move(name), logicalStart, size});
    ++stats_.files;
}

Position Parser::positionAt(uint64_t logical) const {
    if (files_.empty()) return Position{"", logical, logical};
    auto it = std::upper_bound(
        files_.begin(), files_.end(), logical,
        [](uint64_t value, const FileRange& r) { return value < r.logicalStart; });
    if (it == files_.begin()) it = files_.begin();
    else --it;
    // At an exact file start, and when the previous file has ended, prefer the
    // file that owns that byte. This makes offsets stable at rotation seams.
    if (logical >= it->logicalStart + it->size && it + 1 != files_.end() &&
        logical == (it + 1)->logicalStart) {
        ++it;
    }
    uint64_t off = 0;
    if (logical >= it->logicalStart) {
        off = std::min<uint64_t>(logical - it->logicalStart, it->size);
    }
    return Position{it->name, off, logical};
}

int Parser::hexValue(char c) {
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

Parser::Decoded Parser::decodeEscaped(std::string_view input) {
    Decoded result;
    result.value.reserve(input.size());
    auto fail = [&](const char* category, const char* message, size_t at) {
        result.ok = false;
        result.category = category;
        result.message = message;
        result.errorOffset = at;
        return result;
    };

    const size_t n = input.size();
    for (size_t i = 0; i < n;) {
        unsigned char c = static_cast<unsigned char>(input[i]);
        if (c != '\\') {
            result.value.push_back(static_cast<char>(c));
            ++i;
            continue;
        }
        if (i + 1 >= n) {
            return fail("BAD_ESCAPE", "trailing backslash", i);
        }
        char e = input[i + 1];
        switch (e) {
        case '\\': result.value.push_back('\\'); i += 2; continue;
        case '"': result.value.push_back('"'); i += 2; continue;
        case '\'': result.value.push_back('\''); i += 2; continue;
        case 'n': result.value.push_back('\n'); i += 2; continue;
        case 'r': result.value.push_back('\r'); i += 2; continue;
        case 't': result.value.push_back('\t'); i += 2; continue;
        case 'b': result.value.push_back('\b'); i += 2; continue;
        case 'f': result.value.push_back('\f'); i += 2; continue;
        case 'a': result.value.push_back('\a'); i += 2; continue;
        case 'v': result.value.push_back('\v'); i += 2; continue;
        default: break;
        }

        if (e == 'x') {
            if (i + 3 >= n) {
                return fail("BAD_ESCAPE", "incomplete \\x escape", i);
            }
            int hi = hexValue(input[i + 2]);
            int lo = hexValue(input[i + 3]);
            if (hi < 0 || lo < 0) {
                return fail("BAD_ESCAPE", "non-hexadecimal \\x escape", i);
            }
            result.value.push_back(static_cast<char>((hi << 4) | lo));
            i += 4;
            continue;
        }
        if (e == 'u' || e == 'U') {
            const size_t digits = (e == 'u') ? 4 : 8;
            if (i + 2 + digits > n) {
                return fail("BAD_ESCAPE", "incomplete unicode escape", i);
            }
            uint32_t cp = 0;
            for (size_t k = 0; k < digits; ++k) {
                int hv = hexValue(input[i + 2 + k]);
                if (hv < 0) {
                    return fail("BAD_ESCAPE", "non-hexadecimal unicode escape", i);
                }
                cp = (cp << 4) | static_cast<uint32_t>(hv);
            }
            i += 2 + digits;
            if (e == 'u' && cp >= 0xD800 && cp <= 0xDBFF) {
                if (i + 2 > n || input[i] != '\\' || input[i + 1] != 'u') {
                    return fail("LONE_SURROGATE", "high surrogate without low surrogate", i - 6);
                }
                if (i + 6 > n) {
                    return fail("LONE_SURROGATE", "truncated surrogate pair", i - 6);
                }
                uint32_t low = 0;
                for (size_t k = 0; k < 4; ++k) {
                    int hv = hexValue(input[i + 2 + k]);
                    if (hv < 0) {
                        return fail("BAD_ESCAPE", "non-hexadecimal unicode escape", i);
                    }
                    low = (low << 4) | static_cast<uint32_t>(hv);
                }
                if (low < 0xDC00 || low > 0xDFFF) {
                    return fail("LONE_SURROGATE", "high surrogate followed by non-low surrogate", i - 6);
                }
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                i += 6;
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                return fail("LONE_SURROGATE", "lone low surrogate", i - 2 - digits);
            }
            if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                return fail("BAD_ESCAPE", "invalid unicode code point", i - 2 - digits);
            }
            appendCodePoint(cp, result.value);
            continue;
        }
        if (e >= '0' && e <= '7') {
            uint32_t v = 0;
            size_t k = 0;
            while (k < 3 && i + 1 + k < n &&
                   input[i + 1 + k] >= '0' && input[i + 1 + k] <= '7') {
                v = (v << 3) | static_cast<uint32_t>(input[i + 1 + k] - '0');
                ++k;
            }
            if (v > 0xFF) {
                return fail("BAD_ESCAPE", "octal escape out of range", i);
            }
            result.value.push_back(static_cast<char>(v));
            i += 1 + k;
            continue;
        }
        if (std::isalnum(static_cast<unsigned char>(e)) || e == '_') {
            std::string msg = "unknown escape sequence \\";
            msg.push_back(e);
            return fail("BAD_ESCAPE", msg.c_str(), i);
        }
        // Escaping punctuation or whitespace quotes it literally. This makes
        // keys such as `\#sample` and `solvent\ name` unambiguous.
        result.value.push_back(e);
        i += 2;
    }

    size_t bad = 0;
    if (!validateUtf8(result.value, &bad)) {
        return fail("BAD_UTF8", "decoded value is not valid UTF-8", 0);
    }
    return result;
}

bool Parser::isEscapedAt(std::string_view s, size_t pos) {
    size_t backslashes = 0;
    while (pos > 0 && s[pos - 1] == '\\') {
        --pos;
        ++backslashes;
    }
    return (backslashes & 1u) != 0;
}

size_t Parser::findUnescaped(std::string_view s, char needle, size_t from) {
    bool escaped = false;
    for (size_t i = from; i < s.size(); ++i) {
        char c = s[i];
        if (escaped) {
            escaped = false;
            continue;
        }
        if (c == '\\') {
            escaped = true;
            continue;
        }
        if (c == needle) return i;
    }
    return std::string_view::npos;
}

size_t Parser::findLastUnescaped(std::string_view s, char needle) {
    bool escaped = false;
    size_t found = std::string_view::npos;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (escaped) {
            escaped = false;
            continue;
        }
        if (c == '\\') {
            escaped = true;
            continue;
        }
        if (c == needle) found = i;
    }
    return found;
}

std::string_view Parser::trimLeftUnescaped(std::string_view s) {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t') &&
           !isEscapedAt(s, i)) {
        ++i;
    }
    return s.substr(i);
}

std::string_view Parser::trimUnescaped(std::string_view s) {
    s = trimLeftUnescaped(s);
    size_t end = s.size();
    while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t') &&
           !isEscapedAt(s, end - 1)) {
        --end;
    }
    return s.substr(0, end);
}

bool Parser::isBlank(std::string_view line) {
    for (char c : line) {
        if (c != ' ' && c != '\t' && c != '\r') return false;
    }
    return true;
}

bool Parser::prefixMarker(std::string_view line, std::string_view marker,
                          size_t* after) {
    if (line.size() < marker.size() ||
        line.substr(0, marker.size()) != marker) {
        return false;
    }
    size_t p = marker.size();
    if (p == line.size()) {
        if (after) *after = p;
        return true;
    }
    char c = line[p];
    if (c == '|' || c == ' ' || c == '\t') {
        if (after) *after = p;
        return true;
    }
    return false;
}

bool Parser::isBeginLine(std::string_view line) {
    size_t p = 0;
    if (!(prefixMarker(line, "@BEGIN", &p) || prefixMarker(line, "BEGIN", &p) ||
          prefixMarker(line, "DELIVERY-BEGIN", &p) ||
          prefixMarker(line, "DELIVERY_BEGIN", &p))) {
        return false;
    }
    while (p < line.size() && (line[p] == ' ' || line[p] == '\t' || line[p] == '|')) ++p;
    return p >= line.size() || line[p] != '=';
}

bool Parser::isEndLine(std::string_view line) {
    size_t p = 0;
    if (!(prefixMarker(line, "@END", &p) || prefixMarker(line, "END", &p) ||
          prefixMarker(line, "DELIVERY-END", &p) ||
          prefixMarker(line, "DELIVERY_END", &p))) {
        return false;
    }
    while (p < line.size() && (line[p] == ' ' || line[p] == '\t' || line[p] == '|')) ++p;
    return p >= line.size() || line[p] != '=';
}

bool Parser::isStatusLine(std::string_view line) {
    size_t p = 0;
    if (!(prefixMarker(line, "@STATUS", &p) || prefixMarker(line, "STATUS", &p))) {
        return false;
    }
    while (p < line.size() && (line[p] == ' ' || line[p] == '\t' || line[p] == '|')) ++p;
    return p < line.size() && line[p] != '=';
}

void Parser::feed(const char* data, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        char c = data[i];
        if (!discardingLongLine_ && lineBuf_.empty()) {
            lineStartLogical_ = bytesConsumed_;
        }
        if (!discardingLongLine_) {
            lineBuf_.push_back(c);
            if (lineBuf_.size() > stats_.maxLineBytes) {
                stats_.maxLineBytes = lineBuf_.size();
            }
            if (lineBuf_.size() > options_.maxLineBytes) {
                markFault("LINE_TOO_LONG", "line exceeds configured limit",
                          lineStartLogical_);
                if (inRecord_) {
                    // Keep the record alive until its end marker, but the line
                    // itself is no longer inspectable or buffered.
                    discardingLongLine_ = true;
                } else {
                    discardingLongLine_ = true;
                }
                std::string().swap(lineBuf_);
            }
        }
        ++bytesConsumed_;
        if (c == '\n') {
            stats_.bytes = bytesConsumed_;
            currentLineEndLogical_ = bytesConsumed_;
            if (discardingLongLine_) {
                discardingLongLine_ = false;
                lineBuf_.clear();
            } else {
                std::string_view raw(lineBuf_.data(), lineBuf_.size() - 1);
                onLine(raw, true);
                lineBuf_.clear();
            }
        }
    }
    stats_.bytes = bytesConsumed_;
}

void Parser::onLine(std::string_view rawLine, bool hadLf) {
    std::string_view line = rawLine;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (!inRecord_ && (isBlank(line) || (!line.empty() && line.front() == '#'))) {
        return;
    }

    const bool wasInRecord = inRecord_;
    if (wasInRecord) captureRaw(rawLine, hadLf);

    if (isBeginLine(line)) {
        if (wasInRecord) {
            abortRecordBeforeNewBegin(lineStartLogical_);
        }
        beginRecord(line);
        captureRaw(rawLine, hadLf);
        return;
    }
    if (isEndLine(line)) {
        processEnd(line);
        return;
    }
    if (isStatusLine(line)) {
        if (!inRecord_) {
            emitFault("STRAY_STATUS", "status event outside a delivery",
                      lineStartLogical_, "", nullptr);
        } else {
            processStatus(line);
        }
        return;
    }
    if (isBlank(line) || (!line.empty() && line.front() == '#')) return;
    if (!inRecord_) {
        emitFault("STRAY_DATA", "data outside a delivery", lineStartLogical_,
                  "", nullptr);
        return;
    }
    processBody(line);
}

void Parser::captureRaw(std::string_view rawLine, bool hadLf) {
    raw_.append(rawLine);
    if (hadLf) raw_.put('\n');
}

void Parser::beginRecord(std::string_view line) {
    inRecord_ = true;
    bad_ = false;
    firstFault_ = Fault{};
    recordStart_ = positionAt(lineStartLogical_);
    deliveryId_.clear();
    endStatus_.clear();
    recordLineCount_ = 1;
    raw_.clear();
    params_.clear();
    entries_.clear();
    statuses_.clear();
    params_.put('{');
    entries_.put('[');
    statuses_.put('[');
    blockPath_.clear();
    blockHasChild_.clear();
    blockHasChild_.push_back(false);
    firstEntry_ = true;
    firstStatus_ = true;
    discardingLongLine_ = false;

    size_t after = 0;
    if (!(prefixMarker(line, "@BEGIN", &after) ||
          prefixMarker(line, "BEGIN", &after) ||
          prefixMarker(line, "DELIVERY-BEGIN", &after) ||
          prefixMarker(line, "DELIVERY_BEGIN", &after))) {
        markFault("BAD_BEGIN", "unrecognized begin marker", lineStartLogical_);
        return;
    }
    while (after < line.size() && (line[after] == ' ' || line[after] == '\t' ||
                                   line[after] == '|')) {
        ++after;
    }
    size_t end = after;
    bool escaped = false;
    while (end < line.size()) {
        char c = line[end];
        if (escaped) {
            escaped = false;
            ++end;
            continue;
        }
        if (c == '\\') {
            escaped = true;
            ++end;
            continue;
        }
        if (c == '|' || c == ' ' || c == '\t') break;
        ++end;
    }
    std::string_view rawId = line.substr(after, end - after);
    if (rawId.empty()) {
        markFault("BAD_BEGIN", "missing delivery identifier", lineStartLogical_);
        return;
    }
    Decoded id = decodeEscaped(rawId);
    if (!id.ok) {
        markFault(id.category, id.message,
                  lineStartLogical_ + after + id.errorOffset);
        return;
    }
    if (id.value.empty()) {
        markFault("BAD_BEGIN", "empty delivery identifier", lineStartLogical_);
        return;
    }
    deliveryId_ = std::move(id.value);
}

void Parser::processStatus(std::string_view line) {
    size_t p = 0;
    if (!(prefixMarker(line, "@STATUS", &p) ||
          prefixMarker(line, "STATUS", &p))) {
        markFault("BAD_STATUS", "unrecognized status marker", lineStartLogical_);
        return;
    }
    while (p < line.size() && (line[p] == ' ' || line[p] == '\t' || line[p] == '|')) ++p;
    size_t sep1 = findUnescaped(line, '|', p);
    if (sep1 == std::string_view::npos) {
        sep1 = line.find_first_of(" \t", p);
    }
    if (sep1 == std::string_view::npos) {
        markFault("BAD_STATUS", "status needs source and message",
                  lineStartLogical_);
        return;
    }
    std::string_view rawSource = trimUnescaped(line.substr(p, sep1 - p));
    const size_t sourceOffset = static_cast<size_t>(rawSource.data() - line.data());
    size_t q = sep1 + 1;
    while (q < line.size() && (line[q] == ' ' || line[q] == '\t' || line[q] == '|')) ++q;
    size_t sep2 = findUnescaped(line, '|', q);
    if (sep2 == std::string_view::npos) {
        sep2 = line.find_first_of(" \t", q);
    }
    std::string_view rawState;
    std::string_view rawMessage;
    if (sep2 == std::string_view::npos) {
        rawState = std::string_view();
        rawMessage = trimUnescaped(line.substr(q));
    } else {
        rawState = trimUnescaped(line.substr(q, sep2 - q));
        rawMessage = trimUnescaped(line.substr(sep2 + 1));
    }
    const size_t stateOffset = rawState.empty()
                                   ? q
                                   : static_cast<size_t>(rawState.data() - line.data());
    const size_t messageOffset = rawMessage.empty()
                                     ? (sep2 == std::string_view::npos ? q : sep2 + 1)
                                     : static_cast<size_t>(rawMessage.data() - line.data());

    Decoded source = decodeEscaped(rawSource);
    Decoded state = decodeEscaped(rawState);
    Decoded message = decodeEscaped(rawMessage);
    if (!source.ok || source.value.empty()) {
        const Decoded& d = source.ok ? source : source;
        markFault(source.ok ? "BAD_STATUS" : d.category,
                  source.ok ? "empty status source" : d.message,
                  lineStartLogical_ + (source.ok ? sourceOffset : sourceOffset + d.errorOffset));
        return;
    }
    if (!state.ok) {
        markFault(state.category, state.message,
                  lineStartLogical_ + stateOffset + state.errorOffset);
        return;
    }
    if (!message.ok) {
        markFault(message.category, message.message,
                  lineStartLogical_ + messageOffset + message.errorOffset);
        return;
    }
    appendStatus(source, state, message, trimUnescaped(line));
}

void Parser::appendStatus(const Decoded& source, const Decoded& state,
                          const Decoded& message, std::string_view lineLiteral) {
    if (!firstStatus_) statuses_.put(',');
    firstStatus_ = false;
    statuses_.append("{\"source\":");
    std::string temp;
    temp.reserve(64 + source.value.size() + state.value.size());
    appendJsonString(temp, source.value);
    statuses_.append(temp);
    temp.clear();
    statuses_.append(",\"state\":");
    appendJsonString(temp, state.value);
    statuses_.append(temp);
    temp.clear();
    statuses_.append(",\"message\":");
    appendJsonString(temp, message.value);
    statuses_.append(temp);
    temp.clear();
    statuses_.append(",\"literal\":");
    appendJsonString(temp, lineLiteral);
    statuses_.append(temp);
    statuses_.append("}");
}

void Parser::appendParamBlock(std::string_view rawName, const Decoded& name) {
    (void)rawName;
    if (name.value.empty()) {
        markFault("BAD_PARAM", "empty block name", lineStartLogical_);
        return;
    }
    if (blockHasChild_.size() >= 128) {
        markFault("BAD_STRUCTURE", "parameter nesting exceeds 127 levels",
                  lineStartLogical_);
        return;
    }
    std::string temp;
    temp.reserve(64 + name.value.size());
    if (blockHasChild_.back()) temp.push_back(',');
    blockHasChild_.back() = true;
    appendJsonString(temp, name.value);
    temp.push_back(':');
    temp.push_back('{');
    params_.append(temp);
    blockPath_.push_back(name.value);
    blockHasChild_.push_back(false);
}

void Parser::appendParamBlockEmpty(std::string_view rawName, const Decoded& name) {
    (void)rawName;
    if (name.value.empty()) {
        markFault("BAD_PARAM", "empty block name", lineStartLogical_);
        return;
    }
    std::string temp;
    temp.reserve(64 + name.value.size());
    if (blockHasChild_.back()) temp.push_back(',');
    blockHasChild_.back() = true;
    appendJsonString(temp, name.value);
    temp.append(":{}");
    params_.append(temp);
}

void Parser::closeParamBlock() {
    if (blockHasChild_.size() <= 1) {
        markFault("BAD_STRUCTURE", "unmatched closing brace", lineStartLogical_);
        return;
    }
    params_.put('}');
    blockHasChild_.pop_back();
    blockPath_.pop_back();
}

void Parser::appendParamScalar(std::string_view rawKey, const Decoded& key,
                               std::string_view rawValue, const Decoded& value,
                               std::string_view lineLiteral) {
    if (key.value.empty()) {
        markFault("BAD_PARAM", "empty parameter name", lineStartLogical_);
        return;
    }
    std::string temp;
    temp.reserve(96 + key.value.size() + value.value.size());
    if (blockHasChild_.back()) temp.push_back(',');
    blockHasChild_.back() = true;
    appendJsonString(temp, key.value);
    temp.push_back(':');
    appendJsonString(temp, value.value);
    params_.append(temp);

    if (!firstEntry_) entries_.put(',');
    firstEntry_ = false;
    temp.clear();
    temp.append("{\"path\":[");
    for (size_t i = 0; i < blockPath_.size(); ++i) {
        if (i) temp.push_back(',');
        appendJsonString(temp, blockPath_[i]);
    }
    temp.append("],\"key\":");
    appendJsonString(temp, key.value);
    temp.append(",\"key_literal\":");
    appendJsonString(temp, rawKey);
    temp.append(",\"value\":");
    appendJsonString(temp, value.value);
    temp.append(",\"value_literal\":");
    appendJsonString(temp, rawValue);
    temp.append(",\"line\":");
    appendJsonString(temp, lineLiteral);
    temp.append(",\"line_logical_offset\":");
    temp.append(std::to_string(lineStartLogical_));
    temp.push_back('}');
    entries_.append(temp);
}

void Parser::processBody(std::string_view line) {
    const std::string_view originalLine = line;
    line = trimUnescaped(line);
    const size_t baseOffset =
        static_cast<size_t>(line.data() - originalLine.data());
    auto linePos = [&](size_t relative) {
        return lineStartLogical_ + baseOffset + relative;
    };
    if (line.empty()) return;
    if (line.front() == '}') {
        if (line.size() > 1 && trimUnescaped(line.substr(1)) != ";") {
            markFault("BAD_STRUCTURE", "trailing bytes after closing brace",
                      linePos(0));
            return;
        }
        closeParamBlock();
        return;
    }

    size_t eq = findUnescaped(line, '=');
    size_t brace = findUnescaped(line, '{');
    if (brace != std::string_view::npos && (eq == std::string_view::npos || brace < eq)) {
        std::string_view rawName = trimUnescaped(line.substr(0, brace));
        if (!rawName.empty() && rawName.back() == '=') {
            rawName = trimUnescaped(rawName.substr(0, rawName.size() - 1));
        }
        Decoded name = decodeEscaped(rawName);
        if (!name.ok) {
            markFault(name.category, name.message,
                      linePos(static_cast<size_t>(rawName.data() - line.data()) +
                              name.errorOffset));
            return;
        }
        if (!name.ok || name.value.empty()) {
            markFault("BAD_PARAM", "empty block name", linePos(0));
            return;
        }
        std::string_view suffix = trimUnescaped(line.substr(brace + 1));
        if (suffix.empty()) {
            appendParamBlock(rawName, name);
            return;
        }
        if (suffix == "}") {
            appendParamBlockEmpty(rawName, name);
            return;
        }
        size_t close = findLastUnescaped(suffix, '}');
        std::string_view tail = close == std::string_view::npos
                                    ? std::string_view()
                                    : trimUnescaped(suffix.substr(close + 1));
        if (close != std::string_view::npos && tail.empty()) {
            appendParamBlock(rawName, name);
            std::string_view inner = trimUnescaped(suffix.substr(0, close));
            if (!inner.empty()) {
                processInlineStatements(
                    inner, baseOffset + static_cast<size_t>(inner.data() - line.data()));
            }
            closeParamBlock();
        } else {
            markFault("BAD_STRUCTURE", "malformed one-line parameter block",
                      linePos(0));
        }
        return;
    }

    if (eq == std::string_view::npos) {
        // Accept a colon separator as a compatibility spelling, but not when
        // it is embedded in an otherwise non-parameter status-like line.
        size_t colon = findUnescaped(line, ':');
        if (colon != std::string_view::npos) eq = colon;
    }
    if (eq == std::string_view::npos) {
        markFault("BAD_PARAM", "parameter line has no separator",
                  linePos(0));
        return;
    }
    std::string_view rawKey = trimUnescaped(line.substr(0, eq));
    std::string_view rawValue = trimUnescaped(line.substr(eq + 1));
    const size_t keyOffset = static_cast<size_t>(rawKey.data() - line.data());
    const size_t valueOffset = static_cast<size_t>(rawValue.data() - line.data());
    Decoded key = decodeEscaped(rawKey);
    if (!key.ok) {
        markFault(key.category, key.message,
                  linePos(keyOffset + key.errorOffset));
        return;
    }
    Decoded value = decodeEscaped(rawValue);
    if (!value.ok) {
        markFault(value.category, value.message,
                  linePos(valueOffset + value.errorOffset));
        return;
    }
    appendParamScalar(rawKey, key, rawValue, value, line);
}

void Parser::processInlineStatements(std::string_view text, size_t sourceOffset) {
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t semi = findUnescaped(text, ';', pos);
        std::string_view stmt = trimUnescaped(
            text.substr(pos, semi == std::string_view::npos
                                 ? std::string_view::npos
                                 : semi - pos));
        if (!stmt.empty()) {
            size_t eq = findUnescaped(stmt, '=');
            if (eq == std::string_view::npos || findUnescaped(stmt, '{') != std::string_view::npos) {
                markFault("BAD_STRUCTURE", "only scalar items are allowed in a one-line block",
                          lineStartLogical_ + sourceOffset + pos);
            } else {
                std::string_view rawKey = trimUnescaped(stmt.substr(0, eq));
                std::string_view rawValue = trimUnescaped(stmt.substr(eq + 1));
                const size_t keyOff = static_cast<size_t>(rawKey.data() - text.data());
                const size_t valueOff = static_cast<size_t>(rawValue.data() - text.data());
                Decoded key = decodeEscaped(rawKey);
                Decoded value = decodeEscaped(rawValue);
                if (!key.ok) {
                    markFault(key.category, key.message,
                              lineStartLogical_ + sourceOffset + keyOff + key.errorOffset);
                } else if (!value.ok) {
                    markFault(value.category, value.message,
                              lineStartLogical_ + sourceOffset + valueOff + value.errorOffset);
                } else {
                    appendParamScalar(rawKey, key, rawValue, value, stmt);
                }
            }
        }
        if (semi == std::string_view::npos) break;
        pos = semi + 1;
    }
}

void Parser::processEnd(std::string_view line) {
    if (!inRecord_) {
        emitFault("STRAY_END", "end event outside a delivery", lineStartLogical_,
                  "", nullptr);
        return;
    }
    size_t p = 0;
    if (!(prefixMarker(line, "@END", &p) || prefixMarker(line, "END", &p) ||
          prefixMarker(line, "DELIVERY-END", &p) ||
          prefixMarker(line, "DELIVERY_END", &p))) {
        markFault("BAD_END", "unrecognized end marker", lineStartLogical_);
        finishRecord(positionAt(lineStartLogical_), currentLineEndLogical_);
        return;
    }
    while (p < line.size() && (line[p] == ' ' || line[p] == '\t' || line[p] == '|')) ++p;
    size_t end = p;
    bool escaped = false;
    while (end < line.size()) {
        char c = line[end];
        if (escaped) {
            escaped = false;
            ++end;
            continue;
        }
        if (c == '\\') {
            escaped = true;
            ++end;
            continue;
        }
        if (c == '|' || c == ' ' || c == '\t') break;
        ++end;
    }
    std::string_view rawStatus = line.substr(p, end - p);
    if (rawStatus.empty()) {
        markFault("BAD_END", "end marker has no status", lineStartLogical_);
        finishRecord(positionAt(lineStartLogical_), currentLineEndLogical_);
        return;
    }
    Decoded status = decodeEscaped(rawStatus);
    if (!status.ok) {
        markFault(status.category, status.message,
                  lineStartLogical_ + p + status.errorOffset);
        finishRecord(positionAt(lineStartLogical_), currentLineEndLogical_);
        return;
    }
    endStatus_ = std::move(status.value);
    finishRecord(positionAt(lineStartLogical_), currentLineEndLogical_);
}

void Parser::markFault(std::string category, std::string message,
                       uint64_t logical) {
    if (bad_) return;
    bad_ = true;
    firstFault_.category = std::move(category);
    firstFault_.message = std::move(message);
    firstFault_.logical = logical;
}

void Parser::emitFault(const std::string& category, const std::string& message,
                       uint64_t logical, const std::string& deliveryId,
                       const Position* recordStart) {
    if (!errors_) return;
    const Position at = positionAt(logical);
    *errors_ << "{\"category\":";
    writeJsonString(*errors_, category);
    *errors_ << ",\"message\":";
    writeJsonString(*errors_, message);
    *errors_ << ",\"file\":";
    writeJsonString(*errors_, at.file);
    *errors_ << ",\"offset\":" << at.offset
             << ",\"logical_offset\":" << at.logical;
    if (!deliveryId.empty()) {
        *errors_ << ",\"delivery_id\":";
        writeJsonString(*errors_, deliveryId);
    }
    if (recordStart) {
        *errors_ << ",\"record_start_file\":";
        writeJsonString(*errors_, recordStart->file);
        *errors_ << ",\"record_start_offset\":" << recordStart->offset
                 << ",\"record_start_logical\":" << recordStart->logical;
    }
    *errors_ << "}\n";
    ++stats_.errors;
}

void Parser::abortRecordBeforeNewBegin(uint64_t newBeginLogical) {
    if (bad_) {
        emitFault(firstFault_.category, firstFault_.message, firstFault_.logical,
                  deliveryId_, &recordStart_);
    } else {
        emitFault("MISSING_END",
                  "new begin event arrived before end event", newBeginLogical,
                  deliveryId_, &recordStart_);
    }
    raw_.clear();
    params_.clear();
    entries_.clear();
    statuses_.clear();
    blockPath_.clear();
    blockHasChild_.clear();
    inRecord_ = false;
    bad_ = false;
}

void Parser::finishRecord(const Position& endLine, uint64_t endCompleteLogical) {
    if (blockHasChild_.size() != 1) {
        markFault("BAD_STRUCTURE", "delivery ended with unclosed parameter block",
                  lineStartLogical_);
    }
    if (!bad_) {
        params_.put('}');
        entries_.put(']');
        statuses_.put(']');
        if (deliveryId_.empty()) {
            markFault("BAD_BEGIN", "missing delivery identifier", recordStart_.logical);
        } else {
            writeDelivery(endLine, endCompleteLogical);
            ++stats_.deliveries;
            stats_.rawBytes += raw_.size();
        }
    }
    if (bad_) {
        emitFault(firstFault_.category, firstFault_.message, firstFault_.logical,
                  deliveryId_, &recordStart_);
    }
    raw_.clear();
    params_.clear();
    entries_.clear();
    statuses_.clear();
    blockPath_.clear();
    blockHasChild_.clear();
    inRecord_ = false;
    bad_ = false;
}

void Parser::writePositionFields(std::ostream& out, const char* prefix,
                                 const Position& p) const {
    out << ",\"" << prefix << "_file\":";
    writeJsonString(out, p.file);
    out << ",\"" << prefix << "_offset\":" << p.offset
        << ",\"" << prefix << "_logical\":" << p.logical;
}

void Parser::writeSpoolAsJsonString(std::ostream& out, Spool& spool) {
    out.put('"');
    spool.replay([&](std::string_view chunk) {
        writeBytesJsonEscaped(out, chunk);
    });
    out.put('"');
}

void Parser::writeDelivery(const Position& endLine, uint64_t endCompleteLogical) {
    if (!deliveries_) return;
    Position endComplete = positionAt(endCompleteLogical);
    if (endCompleteLogical > 0) {
        // A half-open end position that lands exactly on a rotation seam is
        // reported as (previous-file, size), not (next-file, 0). This keeps the
        // end position independent of whether the next range is known yet.
        endComplete = positionAt(endCompleteLogical - 1);
        ++endComplete.offset;
        endComplete.logical = endCompleteLogical;
    }
    std::ostream& out = *deliveries_;
    out << "{\"delivery_id\":";
    writeJsonString(out, deliveryId_);
    out << ",\"end_status\":";
    writeJsonString(out, endStatus_);
    writePositionFields(out, "start", recordStart_);
    writePositionFields(out, "end", endLine);
    writePositionFields(out, "end_complete", endComplete);
    out << ",\"record_bytes\":" << raw_.size();
    out << ",\"params\":";
    params_.replay([&](std::string_view chunk) { out.write(chunk.data(), chunk.size()); });
    out << ",\"param_entries\":";
    entries_.replay([&](std::string_view chunk) { out.write(chunk.data(), chunk.size()); });
    out << ",\"statuses\":";
    statuses_.replay([&](std::string_view chunk) { out.write(chunk.data(), chunk.size()); });
    if (options_.includeRaw) {
        out << ",\"raw_record\":";
        writeSpoolAsJsonString(out, raw_);
    }
    out << "}\n";
}

void Parser::emitUnclosed() {
    const Position cur = positionAt(bytesConsumed_);
    if (bad_) {
        emitFault(firstFault_.category, firstFault_.message, firstFault_.logical,
                  deliveryId_, &recordStart_);
    }
    emitFault("UNCLOSED_DELIVERY",
              "stream ended before the delivery end event", recordStart_.logical,
              deliveryId_, &recordStart_);
    (void)cur;
    stats_.pending = 1;
}

void Parser::finish() {
    if (!discardingLongLine_ && !lineBuf_.empty()) {
        currentLineEndLogical_ = bytesConsumed_;
        std::string_view raw(lineBuf_.data(), lineBuf_.size());
        onLine(raw, false);
        lineBuf_.clear();
    }
    discardingLongLine_ = false;
    if (inRecord_) emitUnclosed();
}

void Parser::writePendingJsonl(std::ostream& out) {
    if (!inRecord_) return;
    const Position cur = positionAt(bytesConsumed_);
    out << "{\"delivery_id\":";
    writeJsonString(out, deliveryId_);
    writePositionFields(out, "start", recordStart_);
    writePositionFields(out, "current", cur);
    out << ",\"buffered_bytes\":" << raw_.size()
        << ",\"healthy\":" << (bad_ ? "false" : "true")
        << ",\"block_path\":[";
    for (size_t i = 0; i < blockPath_.size(); ++i) {
        if (i) out.put(',');
        writeJsonString(out, blockPath_[i]);
    }
    out.put(']');
    if (bad_) {
        const Position at = positionAt(firstFault_.logical);
        out << ",\"error_category\":";
        writeJsonString(out, firstFault_.category);
        out << ",\"error_file\":";
        writeJsonString(out, at.file);
        out << ",\"error_offset\":" << at.offset
            << ",\"error_logical_offset\":" << at.logical;
    }
    out << "}\n";
}

} // namespace delivery
