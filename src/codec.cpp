#include "astro/codec.hpp"

#include <array>
#include <cstdio>

namespace astro {

namespace {

int hexValue(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

bool parseHex4(std::string_view text, std::size_t offset, uint32_t& value) {
    if (offset + 4 > text.size()) return false;
    value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        int digit = hexValue(text[offset + i]);
        if (digit < 0) return false;
        value = (value << 4) | static_cast<uint32_t>(digit);
    }
    return true;
}

}  // namespace

void appendUtf8(uint32_t code_point, std::string& output) {
    if (code_point <= 0x7F) {
        output.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FF) {
        output.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
        output.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    } else if (code_point <= 0xFFFF) {
        output.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
        output.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
        output.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    } else if (code_point <= 0x10FFFF) {
        output.push_back(static_cast<char>(0xF0 | (code_point >> 18)));
        output.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
        output.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
        output.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    }
}

bool decodeEscaped(std::string_view raw, std::string& decoded,
                   DecodeError* error) {
    decoded.clear();
    decoded.reserve(raw.size());
    std::size_t i = 0;
    while (i < raw.size()) {
        unsigned char byte = static_cast<unsigned char>(raw[i]);
        if (byte != '\\') {
            decoded.push_back(raw[i]);
            ++i;
            continue;
        }

        if (i + 1 >= raw.size()) {
            if (error) *error = {"BAD_ESCAPE", i};
            return false;
        }
        char escape = raw[i + 1];
        switch (escape) {
            case '\\': decoded.push_back('\\'); i += 2; break;
            case '"': decoded.push_back('"'); i += 2; break;
            case 'n': decoded.push_back('\n'); i += 2; break;
            case 'r': decoded.push_back('\r'); i += 2; break;
            case 't': decoded.push_back('\t'); i += 2; break;
            case 'u': {
                uint32_t code_point = 0;
                if (!parseHex4(raw, i + 2, code_point)) {
                    if (error) *error = {"BAD_ESCAPE", i};
                    return false;
                }
                if (code_point >= 0xD800 && code_point <= 0xDBFF) {
                    std::size_t low_escape = i + 6;
                    uint32_t low = 0;
                    if (low_escape + 6 > raw.size() ||
                        raw[low_escape] != '\\' || raw[low_escape + 1] != 'u' ||
                        !parseHex4(raw, low_escape + 2, low) ||
                        low < 0xDC00 || low > 0xDFFF) {
                        if (error) *error = {"LONE_SURROGATE", i};
                        return false;
                    }
                    code_point = 0x10000 +
                                ((code_point - 0xD800) << 10) +
                                (low - 0xDC00);
                    i = low_escape + 6;
                } else if (code_point >= 0xDC00 && code_point <= 0xDFFF) {
                    if (error) *error = {"LONE_SURROGATE", i};
                    return false;
                } else {
                    i += 6;
                }
                appendUtf8(code_point, decoded);
                break;
            }
            default:
                if (error) *error = {"BAD_ESCAPE", i};
                return false;
        }
    }
    return true;
}

std::string encodeWire(std::string_view utf8_value, bool escape_non_ascii) {
    std::string output;
    output.reserve(utf8_value.size() * 2);
    std::size_t i = 0;
    while (i < utf8_value.size()) {
        unsigned char byte = static_cast<unsigned char>(utf8_value[i]);
        if (byte == '\\') { output += "\\\\"; ++i; continue; }
        if (byte == '"') { output += "\\\""; ++i; continue; }
        if (byte == '\n') { output += "\\n"; ++i; continue; }
        if (byte == '\r') { output += "\\r"; ++i; continue; }
        if (byte == '\t') { output += "\\t"; ++i; continue; }
        if (byte < 0x20) {
            char buffer[16];
            std::snprintf(buffer, sizeof(buffer), "\\u%04X", byte);
            output += buffer;
            ++i;
            continue;
        }
        if (!escape_non_ascii || byte < 0x80) {
            output.push_back(utf8_value[i]);
            ++i;
            continue;
        }

        uint32_t code_point = 0;
        std::size_t length = 0;
        if ((byte & 0xE0) == 0xC0 && i + 1 < utf8_value.size()) {
            code_point = byte & 0x1F; length = 2;
        } else if ((byte & 0xF0) == 0xE0 && i + 2 < utf8_value.size()) {
            code_point = byte & 0x0F; length = 3;
        } else if ((byte & 0xF8) == 0xF0 && i + 3 < utf8_value.size()) {
            code_point = byte & 0x07; length = 4;
        } else {
            output.push_back(utf8_value[i]);
            ++i;
            continue;
        }
        bool valid = true;
        for (std::size_t j = 1; j < length; ++j) {
            unsigned char continuation =
                static_cast<unsigned char>(utf8_value[i + j]);
            if ((continuation & 0xC0) != 0x80) { valid = false; break; }
            code_point = (code_point << 6) | (continuation & 0x3F);
        }
        if (!valid) {
            output.push_back(utf8_value[i]);
            ++i;
            continue;
        }
        if (code_point > 0xFFFF) {
            uint32_t adjusted = code_point - 0x10000;
            uint32_t high = 0xD800 + (adjusted >> 10);
            uint32_t low = 0xDC00 + (adjusted & 0x3FF);
            char buffer[16];
            std::snprintf(buffer, sizeof(buffer), "\\u%04X\\u%04X", high, low);
            output += buffer;
        } else {
            char buffer[16];
            std::snprintf(buffer, sizeof(buffer), "\\u%04X", code_point);
            output += buffer;
        }
        i += length;
    }
    return output;
}

std::size_t countReplacementCharacters(std::string_view utf8) {
    const std::string replacement = "\xEF\xBF\xBD";
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = utf8.find(replacement, pos)) != std::string_view::npos) {
        ++count;
        pos += replacement.size();
    }
    return count;
}

}  // namespace astro
