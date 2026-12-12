#pragma once

#include <ostream>
#include <string>
#include <string_view>

namespace astro {

inline void writeJsonString(std::ostream& out, std::string_view value) {
    out.put('"');
    for (unsigned char ch : value) {
        switch (ch) {
            case '"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\b': out << "\\b"; break;
            case '\f': out << "\\f"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (ch < 0x20) {
                    static const char hex[] = "0123456789abcdef";
                    out << "\\u00" << hex[(ch >> 4) & 0x0F] << hex[ch & 0x0F];
                } else {
                    out.put(static_cast<char>(ch));
                }
                break;
        }
    }
    out.put('"');
}

inline std::string jsonString(std::string_view value) {
    std::string result;
    result.reserve(value.size() + 2);
    result.push_back('"');
    for (unsigned char ch : value) {
        switch (ch) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (ch < 0x20) {
                    static const char hex[] = "0123456789abcdef";
                    result += "\\u00";
                    result.push_back(hex[(ch >> 4) & 0x0F]);
                    result.push_back(hex[ch & 0x0F]);
                } else {
                    result.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    result.push_back('"');
    return result;
}

}  // namespace astro
