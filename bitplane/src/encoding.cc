#include "bitplane/encoding.h"

#include <cstring>

namespace bitplane {



uint8_t width_code(uint8_t word_width_bits) {
    switch (word_width_bits) {
        case 8: return 1;
        case 16: return 2;
        case 32: return 4;
        case 64: return 8;
        default: return 0;
    }
}

uint8_t decode_width_code(uint8_t code) {
    switch (code) {
        case 1: return 8;
        case 2: return 16;
        case 4: return 32;
        case 8: return 64;
        default: return 0;
    }
}

std::vector<uint8_t> pack_payload(const uint8_t* canonical_bits,
                                  uint32_t bit_count,
                                  BitOrder source_order) {
    const uint32_t bytes = (bit_count + 7u) / 8u;
    std::vector<uint8_t> payload(bytes, 0);
    if (source_order == BitOrder::LSB_FIRST) {
        for (uint32_t bit = 0; bit < bit_count; ++bit) {
            payload[bit / 8] |= static_cast<uint8_t>(
                canonical_bits[bit] << (bit % 8));
        }
    } else {
        for (uint32_t bit = 0; bit < bit_count; ++bit) {
            payload[bit / 8] |= static_cast<uint8_t>(
                canonical_bits[bit] << (7 - (bit % 8)));
        }
    }
    return payload;
}

std::vector<uint8_t> unpack_payload(const uint8_t* payload,
                                    uint32_t bit_count,
                                    BitOrder source_order) {
    std::vector<uint8_t> bits(bit_count, 0);
    for (uint32_t bit = 0; bit < bit_count; ++bit) {
        const uint8_t byte = payload[bit / 8];
        const uint8_t shift = source_order == BitOrder::LSB_FIRST
                                  ? static_cast<uint8_t>(bit % 8)
                                  : static_cast<uint8_t>(7 - (bit % 8));
        bits[bit] = static_cast<uint8_t>((byte >> shift) & 1u);
    }
    return bits;
}

std::vector<uint8_t> build_frame(uint8_t word_width_bits,
                                 uint8_t layout_selector,
                                 const uint8_t* canonical_bits,
                                 uint32_t bit_count,
                                 BitOrder source_order) {
    std::vector<uint8_t> frame;
    frame.push_back(width_code(word_width_bits));
    frame.push_back(layout_selector);
    std::vector<uint8_t> payload =
        pack_payload(canonical_bits, bit_count, source_order);
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

uint64_t RandomBits::next_u64() {
    uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

uint32_t RandomBits::uniform(uint32_t bound) {
    return bound == 0 ? 0u
                      : static_cast<uint32_t>(next_u64() % bound);
}

}  // namespace bitplane
