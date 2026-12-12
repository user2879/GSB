#include "specfmt/utf8.hpp"

#include <cstring>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace specfmt {
namespace {

// 0 = accept, 1..3 = generic continuation counts, 4..7 = constrained first
// continuation after E0, ED, F0 and F4 respectively.
constexpr std::uint8_t kLow[8] = {0, 0x80, 0x80, 0x80, 0xa0, 0x80, 0x90, 0x80};
constexpr std::uint8_t kHigh[8] = {0, 0xbf, 0xbf, 0xbf, 0xbf, 0x9f, 0xbf, 0x8f};
constexpr std::uint8_t kNext[8] = {0, 0, 1, 2, 1, 1, 2, 2};

Category classify_continuation_error(std::uint8_t state, std::uint8_t byte) {
  if (byte >= 0x80 && byte <= 0xbf) {
    if (state == 4) return Category::overlong;
    if (state == 5) return Category::surrogate;
    if (state == 6) return Category::overlong;
    if (state == 7) return Category::out_of_range;
  }
  return Category::invalid_continuation;
}

Category classify_lead_error(std::uint8_t byte) {
  if (byte >= 0x80 && byte <= 0xbf) return Category::orphan_continuation;
  if (byte == 0xc0 || byte == 0xc1) return Category::overlong;
  if (byte >= 0xf5 && byte <= 0xf7) return Category::out_of_range;
  return Category::invalid_lead;
}

#if defined(__SSE2__)
bool five_generic_three_byte_sequences(const std::uint8_t* data) {
  const __m128i bytes =
      _mm_loadu_si128(reinterpret_cast<const __m128i*>(data));
  const __m128i high_four = _mm_set1_epi8(static_cast<char>(0xf0));
  const __m128i generic_lead =
      _mm_cmpeq_epi8(_mm_and_si128(bytes, high_four),
                     _mm_set1_epi8(static_cast<char>(0xe0)));
  const __m128i constrained =
      _mm_or_si128(_mm_cmpeq_epi8(bytes, _mm_set1_epi8(static_cast<char>(0xe0))),
                   _mm_cmpeq_epi8(bytes, _mm_set1_epi8(static_cast<char>(0xed))));
  const __m128i lead = _mm_andnot_si128(constrained, generic_lead);
  const __m128i continuation = _mm_cmpeq_epi8(
      _mm_and_si128(bytes, _mm_set1_epi8(static_cast<char>(0xc0))),
      _mm_set1_epi8(static_cast<char>(0x80)));

  // Five three-byte characters occupy 15 bytes. The sixteenth byte is ignored.
  constexpr std::uint32_t kLeadPositions = 0x1249u;
  constexpr std::uint32_t kContinuationPositions = 0x6db6u;
  constexpr std::uint32_t kActiveMask = 0x7fffu;
  const std::uint32_t leads =
      static_cast<std::uint32_t>(_mm_movemask_epi8(lead));
  const std::uint32_t continuations =
      static_cast<std::uint32_t>(_mm_movemask_epi8(continuation));
  return (((leads ^ kLeadPositions) | (continuations ^ kContinuationPositions)) &
          kActiveMask) == 0;
}
#endif

}  // namespace

const char* category_name(Category category) {
  switch (category) {
    case Category::none:
      return "none";
    case Category::truncated:
      return "truncated";
    case Category::overlong:
      return "overlong";
    case Category::surrogate:
      return "surrogate";
    case Category::orphan_continuation:
      return "orphan_continuation";
    case Category::invalid_continuation:
      return "invalid_continuation";
    case Category::invalid_lead:
      return "invalid_lead";
    case Category::out_of_range:
      return "out_of_range";
    case Category::count:
      return "count";
  }
  return "unknown";
}

const char* category_name_zh(Category category) {
  switch (category) {
    case Category::none:
      return "无";
    case Category::truncated:
      return "截断";
    case Category::overlong:
      return "过长编码";
    case Category::surrogate:
      return "代理对编码";
    case Category::orphan_continuation:
      return "孤立续字节";
    case Category::invalid_continuation:
      return "非法续字节";
    case Category::invalid_lead:
      return "非法首字节";
    case Category::out_of_range:
      return "码点越界";
    case Category::count:
      return "计数";
  }
  return "未知";
}

void Utf8Validator::reset() {
  category_ = Category::none;
  position_ = 0;
  error_offset_ = 0;
  lead_offset_ = 0;
  state_ = 0;
}

void Utf8Validator::set_error(Category category, std::uint32_t offset) {
  if (category_ == Category::none) {
    category_ = category;
    error_offset_ = offset;
  }
}

void Utf8Validator::feed(const std::uint8_t* data, std::size_t size) {
  if (category_ != Category::none || size == 0) return;

  std::uint8_t state = state_;
  std::uint32_t position = position_;
  std::uint32_t lead_offset = lead_offset_;
  Category category = category_;
  std::size_t i = 0;
  while (i < size && category == Category::none) {
    if (state == 0 && i + 4 * sizeof(std::uint64_t) <= size) {
      std::uint64_t first = 0;
      std::uint64_t second = 0;
      std::uint64_t third = 0;
      std::uint64_t fourth = 0;
      std::memcpy(&first, data + i, sizeof(first));
      std::memcpy(&second, data + i + sizeof(first), sizeof(second));
      std::memcpy(&third, data + i + 2 * sizeof(first), sizeof(third));
      std::memcpy(&fourth, data + i + 3 * sizeof(first), sizeof(fourth));
      if (((first | second | third | fourth) &
           0x8080808080808080ull) == 0) {
        i += 4 * sizeof(std::uint64_t);
        position += 4 * sizeof(std::uint64_t);
        continue;
      }
    }
    if (state == 0 && i + 2 * sizeof(std::uint64_t) <= size) {
      std::uint64_t first = 0;
      std::uint64_t second = 0;
      std::memcpy(&first, data + i, sizeof(first));
      std::memcpy(&second, data + i + sizeof(first), sizeof(second));
      if (((first | second) & 0x8080808080808080ull) == 0) {
        i += 2 * sizeof(std::uint64_t);
        position += 2 * sizeof(std::uint64_t);
        continue;
      }
    }

    const std::uint8_t byte = data[i];
    if (state == 0) {
      if (byte < 0x80) {
        ++i;
        ++position;
        continue;
      }
#if defined(__SSE2__)
      if (i + 16 <= size && five_generic_three_byte_sequences(data + i)) {
        i += 15;
        position += 15;
        continue;
      }
#endif
      // Complete sequences are much more common than sequences split across
      // feed() calls. Consuming them without touching the continuation state
      // avoids three state transitions per non-ASCII character.
      if (i + 3 <= size) {
        const std::uint8_t b1 = data[i + 1];
        const std::uint8_t b2 = data[i + 2];
        if (byte >= 0xe1 && byte <= 0xef && byte != 0xed &&
            b1 >= 0x80 && b1 <= 0xbf && b2 >= 0x80 && b2 <= 0xbf) {
          i += 3;
          position += 3;
          continue;
        }
      }
      if (i + 4 <= size) {
        const std::uint8_t b1 = data[i + 1];
        const std::uint8_t b2 = data[i + 2];
        const std::uint8_t b3 = data[i + 3];
        if (byte >= 0xf1 && byte <= 0xf3 && b1 >= 0x80 && b1 <= 0xbf &&
            b2 >= 0x80 && b2 <= 0xbf && b3 >= 0x80 && b3 <= 0xbf) {
          i += 4;
          position += 4;
          continue;
        }
      }
      if (i + 2 <= size) {
        const std::uint8_t b1 = data[i + 1];
        if (byte >= 0xc2 && byte <= 0xdf && b1 >= 0x80 && b1 <= 0xbf) {
          i += 2;
          position += 2;
          continue;
        }
      }

      std::uint8_t next = 0;
      if (byte >= 0xc2 && byte <= 0xdf) {
        next = 1;
      } else if (byte == 0xe0) {
        next = 4;
      } else if ((byte >= 0xe1 && byte <= 0xec) ||
                 (byte >= 0xee && byte <= 0xef)) {
        next = 2;
      } else if (byte == 0xed) {
        next = 5;
      } else if (byte == 0xf0) {
        next = 6;
      } else if (byte >= 0xf1 && byte <= 0xf3) {
        next = 3;
      } else if (byte == 0xf4) {
        next = 7;
      } else {
        category = classify_lead_error(byte);
        if (category_ == Category::none && category != Category::none) {
          error_offset_ = position;
        }
        break;
      }
      state = next;
      lead_offset = position;
    } else {
      if (byte < kLow[state] || byte > kHigh[state]) {
        category = classify_continuation_error(state, byte);
        if (category != Category::none) {
          error_offset_ = lead_offset;
        }
        break;
      }
      state = kNext[state];
    }
    ++i;
    ++position;
  }

  state_ = state;
  position_ = position;
  lead_offset_ = lead_offset;
  category_ = category;
}

void Utf8Validator::finish() {
  if (category_ == Category::none && state_ != 0) {
    set_error(Category::truncated, lead_offset_);
  }
}

}  // namespace specfmt
