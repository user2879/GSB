#pragma once
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>

namespace delivery {

// Append a UTF-8 string using the same minimal, deterministic JSON escaping
// everywhere in the kernel and in the independent generator: quote, reverse
// solidus, and C0 controls are escaped; valid non-ASCII UTF-8 is emitted raw.
inline void appendJsonString(std::string& out, std::string_view s) {
    out.push_back('"');
    constexpr char kHex[] = "0123456789abcdef";
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out.push_back(kHex[c >> 4]);
                out.push_back(kHex[c & 0xF]);
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    out.push_back('"');
}

inline void writeJsonString(std::ostream& out, std::string_view s) {
    constexpr char kHex[] = "0123456789abcdef";
    out.put('"');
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
    out.put('"');
}

// UTF-8 validator used after unescaping. It rejects overlong encodings,
// surrogate code points, truncated sequences, and values above U+10FFFF.
// Returns false and sets badOffset to the first invalid byte on failure.
inline bool validateUtf8(std::string_view s, size_t* badOffset = nullptr) {
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    const size_t n = s.size();
    size_t i = 0;
    while (i < n) {
        unsigned char c = p[i];
        if (c < 0x80) { ++i; continue; }
        size_t need = 0;
        uint32_t cp = 0;
        uint32_t min = 0;
        if ((c & 0xE0) == 0xC0) { need = 1; cp = c & 0x1F; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { need = 2; cp = c & 0x0F; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { need = 3; cp = c & 0x07; min = 0x10000; }
        else { if (badOffset) *badOffset = i; return false; }
        if (i + need >= n) { if (badOffset) *badOffset = i; return false; }
        for (size_t k = 1; k <= need; ++k) {
            unsigned char cc = p[i + k];
            if ((cc & 0xC0) != 0x80) {
                if (badOffset) *badOffset = i + k;
                return false;
            }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            if (badOffset) *badOffset = i;
            return false;
        }
        i += need + 1;
    }
    return true;
}

} // namespace delivery
