#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace astro {

struct DecodeError {
    std::string category;
    std::size_t value_offset = 0;
};

// Decodes the wire escaping used by the AstroNotify/1 format. Plain UTF-8
// bytes are copied unchanged. Valid \uXXXX and surrogate pairs are encoded
// back to UTF-8. Returns false and fills error on a malformed escape.
bool decodeEscaped(std::string_view raw, std::string& decoded,
                   DecodeError* error = nullptr);

// Encodes a UTF-8 logical value using the wire escape rules. When
// escape_non_ascii is true, every non-ASCII code point uses \uXXXX or a
// surrogate pair; otherwise multibyte UTF-8 is copied verbatim.
std::string encodeWire(std::string_view utf8_value,
                       bool escape_non_ascii = false);

void appendUtf8(uint32_t code_point, std::string& output);

// Counts Unicode replacement characters in a UTF-8 string. The kernel never
// inserts U+FFFD; this helper is used by acceptance checks.
std::size_t countReplacementCharacters(std::string_view utf8);

}  // namespace astro
