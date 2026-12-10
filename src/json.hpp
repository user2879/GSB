// Minimal deterministic JSON writing helpers shared by the kernel and the
// generator. No third-party dependencies. Output encoding is canonical enough
// for byte-identical comparison between independent producers.
#pragma once
#include <string>
#include <string_view>
#include <cstdio>
#include <cstdint>
#include <ostream>

namespace tns {

inline std::string jsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

inline std::string jstr(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    out += jsonEscape(s);
    out.push_back('"');
    return out;
}

// Zero-extra-allocation streaming variant: writes the quoted/escaped string
// straight into an ostream using a small stack buffer for control escapes.
inline void writeJStr(std::ostream& os, std::string_view s) {
    os.put('"');
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 0x20 && c != '"' && c != '\\') {
            size_t j = i + 1;
            while (j < s.size()) {
                unsigned char d = static_cast<unsigned char>(s[j]);
                if (d < 0x20 || d == '"' || d == '\\') break;
                ++j;
            }
            os.write(s.data() + i, static_cast<std::streamsize>(j - i));
            i = j;
            continue;
        }
        switch (c) {
            case '"':  os.write("\\\"", 2); break;
            case '\\': os.write("\\\\", 2); break;
            case '\b': os.write("\\b", 2); break;
            case '\f': os.write("\\f", 2); break;
            case '\n': os.write("\\n", 2); break;
            case '\r': os.write("\\r", 2); break;
            case '\t': os.write("\\t", 2); break;
            default: {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                os.write(buf, 6);
                break;
            }
        }
        ++i;
    }
    os.put('"');
}

} // namespace tns
