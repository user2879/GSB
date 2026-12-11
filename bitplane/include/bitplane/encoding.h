#ifndef BITPLANE_ENCODING_H
#define BITPLANE_ENCODING_H

#include <cstdint>
#include <vector>

#include "bitplane/types.h"

namespace bitplane {

// Width code used inside the on-disk per-record frame.
uint8_t width_code(uint8_t word_width_bits);
uint8_t decode_width_code(uint8_t code);  // 0 when unknown

// Builds a frame payload (the bytes after width code and layout selector)
// from canonical bit values: canonical bit b is transmission bit b, i.e. it is
// bit b of the declared conceptual word when source_order == LSB_FIRST.
std::vector<uint8_t> pack_payload(const uint8_t* canonical_bits,
                                  uint32_t bit_count,
                                  BitOrder source_order);

// Inverse of pack_payload, used by the test oracle.
std::vector<uint8_t> unpack_payload(const uint8_t* payload,
                                    uint32_t bit_count,
                                    BitOrder source_order);

// Full frame for a record: width code + layout selector + payload.
std::vector<uint8_t> build_frame(uint8_t word_width_bits,
                                 uint8_t layout_selector,
                                 const uint8_t* canonical_bits,
                                 uint32_t bit_count,
                                 BitOrder source_order);

// Pseudo-random deterministic data generator (splitmix64 based) so tests and
// the benchmark build identical batches.
class RandomBits {
public:
    explicit RandomBits(uint64_t seed) : state_(seed) {}
    uint64_t next_u64();
    bool next_bit() { return (next_u64() & 1ULL) != 0; }
    uint32_t uniform(uint32_t bound);  // [0, bound)

private:
    uint64_t state_;
};

}  // namespace bitplane

#endif
