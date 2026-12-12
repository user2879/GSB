#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sys/resource.h>
#include <functional>
#include <string>
#include <vector>

namespace calbatch {

inline constexpr std::size_t kRecordSize = 64;
inline constexpr std::size_t kMeasurementOffset = 24;
inline constexpr std::size_t kMeasurementCount = 5;
inline constexpr std::size_t kMeasurementBytes = kMeasurementCount * sizeof(double);
inline constexpr std::array<char, 4> kMagic = {'C', 'A', 'L', '6'};

inline uint16_t loadU16LE(const uint8_t* data) {
    return static_cast<uint16_t>(static_cast<uint16_t>(data[0]) |
                                 static_cast<uint16_t>(static_cast<uint16_t>(data[1]) << 8));
}

inline uint32_t loadU32LE(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) |
           (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) |
           (static_cast<uint32_t>(data[3]) << 24);
}

inline uint64_t loadU64LE(const uint8_t* data) {
    uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(data[i]) << (8 * i);
    }
    return value;
}

inline double loadF64LE(const uint8_t* data) {
    uint64_t bits = loadU64LE(data);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    bits = __builtin_bswap64(bits);
#endif
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline void storeU16LE(uint8_t* data, uint16_t value) {
    data[0] = static_cast<uint8_t>(value & 0xffu);
    data[1] = static_cast<uint8_t>((value >> 8) & 0xffu);
}

inline void storeU32LE(uint8_t* data, uint32_t value) {
    data[0] = static_cast<uint8_t>(value & 0xffu);
    data[1] = static_cast<uint8_t>((value >> 8) & 0xffu);
    data[2] = static_cast<uint8_t>((value >> 16) & 0xffu);
    data[3] = static_cast<uint8_t>((value >> 24) & 0xffu);
}

inline void storeF64LE(uint8_t* data, double value) {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    bits = __builtin_bswap64(bits);
#endif
    for (std::size_t i = 0; i < 8; ++i) {
        data[i] = static_cast<uint8_t>((bits >> (8 * i)) & 0xffu);
    }
}

struct RecordView {
    const uint8_t* bytes = nullptr;
    bool magic_ok = false;
    uint32_t station_id = 0;
    uint32_t batch_id = 0;
    uint32_t sequence = 0;
    uint16_t flags = 0;
    uint16_t sample_count = 0;
    uint32_t quality = 0;
    std::array<double, kMeasurementCount> measurements{};
    bool zero_measurements = true;
};

inline bool magicMatches(const uint8_t* bytes) {
    return std::memcmp(bytes, kMagic.data(), kMagic.size()) == 0;
}

inline bool measurementPayloadIsZero(const uint8_t* bytes) {
    for (std::size_t i = kMeasurementOffset; i < kRecordSize; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

inline RecordView decodeRecord(const uint8_t* bytes) {
    RecordView record;
    record.bytes = bytes;
    record.magic_ok = magicMatches(bytes);
    record.station_id = loadU32LE(bytes + 4);
    record.batch_id = loadU32LE(bytes + 8);
    record.sequence = loadU32LE(bytes + 12);
    record.flags = loadU16LE(bytes + 16);
    record.sample_count = loadU16LE(bytes + 18);
    record.quality = loadU32LE(bytes + 20);
    for (std::size_t i = 0; i < kMeasurementCount; ++i) {
        record.measurements[i] = loadF64LE(bytes + kMeasurementOffset + i * sizeof(double));
    }
    record.zero_measurements = measurementPayloadIsZero(bytes);
    return record;
}

inline std::array<uint8_t, kRecordSize> encodeRecord(
    uint32_t station_id,
    uint32_t batch_id,
    uint32_t sequence,
    const std::array<double, kMeasurementCount>& measurements,
    uint16_t flags = 0,
    uint16_t sample_count = static_cast<uint16_t>(kMeasurementCount),
    uint32_t quality = 0) {
    std::array<uint8_t, kRecordSize> bytes{};
    std::memcpy(bytes.data(), kMagic.data(), kMagic.size());
    storeU32LE(bytes.data() + 4, station_id);
    storeU32LE(bytes.data() + 8, batch_id);
    storeU32LE(bytes.data() + 12, sequence);
    storeU16LE(bytes.data() + 16, flags);
    storeU16LE(bytes.data() + 18, sample_count);
    storeU32LE(bytes.data() + 20, quality);
    for (std::size_t i = 0; i < kMeasurementCount; ++i) {
        storeF64LE(bytes.data() + kMeasurementOffset + i * sizeof(double), measurements[i]);
    }
    return bytes;
}

class RecordFramer {
public:
    template <class Emit>
    void feed(const uint8_t* data, std::size_t length, uint64_t base_offset, Emit emit) {
        std::size_t position = 0;

        if (carry_length_ > 0) {
            const std::size_t needed = kRecordSize - carry_length_;
            if (length < needed) {
                std::memcpy(carry_.data() + carry_length_, data, length);
                carry_length_ += length;
                return;
            }

            std::array<uint8_t, kRecordSize> block{};
            std::memcpy(block.data(), carry_.data(), carry_length_);
            std::memcpy(block.data() + carry_length_, data, needed);
            emit(block.data(), carry_start_);

            position = needed;
            while (position + kRecordSize <= length) {
                emit(data + position, base_offset + static_cast<uint64_t>(position));
                position += kRecordSize;
            }

            const std::size_t residual = length - position;
            if (residual > 0) {
                std::memcpy(carry_.data(), data + position, residual);
                carry_length_ = residual;
                carry_start_ = base_offset + static_cast<uint64_t>(position);
            } else {
                resetCarry();
            }
            return;
        }

        while (position + kRecordSize <= length) {
            emit(data + position, base_offset + static_cast<uint64_t>(position));
            position += kRecordSize;
        }

        const std::size_t residual = length - position;
        if (residual > 0) {
            std::memcpy(carry_.data(), data + position, residual);
            carry_length_ = residual;
            carry_start_ = base_offset + static_cast<uint64_t>(position);
        }
    }

    std::size_t pendingLength() const { return carry_length_; }
    uint64_t pendingStart() const { return carry_start_; }
    const uint8_t* pendingData() const { return carry_.data(); }

    void reset() { resetCarry(); }

private:
    void resetCarry() {
        carry_length_ = 0;
        carry_start_ = 0;
        carry_.fill(0);
    }

    std::array<uint8_t, kRecordSize - 1> carry_{};
    std::size_t carry_length_ = 0;
    uint64_t carry_start_ = 0;
};

inline uint64_t peakRssKib() {
#ifdef __linux__
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<uint64_t>(usage.ru_maxrss);
    }
#endif
    return 0;
}

} // namespace calbatch
