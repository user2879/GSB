#ifndef BITPLANE_TYPES_H
#define BITPLANE_TYPES_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bitplane {

// Source/target bit ordering.
// LSB_FIRST: the least significant bit is transmission bit 0.
// MSB_FIRST: the most significant bit of the declared word is transmission
//            bit 0.
enum class BitOrder : uint8_t { LSB_FIRST = 0, MSB_FIRST = 1 };

// Per-record rejection / acceptance state.
enum class RecordStatus : uint8_t {
    OK = 0,
    TRUNCATED = 1,             // not enough bytes for the fixed frame
    BAD_WORD_WIDTH = 2,        // width code unknown or smaller than the bits
    BAD_PADDING = 3,           // padding bits outside the declared bits are set
    BAD_LAYOUT_SELECTOR = 4    // per-record layout id is not declared
};

struct FieldLayout {
    uint8_t width = 0;  // bit width of the field, 1..24
};

struct BatchDescriptor {
    uint32_t record_count = 0;
    std::vector<FieldLayout> fields;        // base layout, 4..32 fields
    BitOrder source_order = BitOrder::LSB_FIRST;
    BitOrder target_order = BitOrder::LSB_FIRST;
    uint32_t plane_count = 0;               // must equal sum of field widths
    std::vector<std::vector<FieldLayout>> alternate_layouts;  // per-record ids >= 1

    uint32_t total_bits() const {
        uint32_t total = 0;
        for (const FieldLayout& f : fields) total += f.width;
        return total;
    }
};

struct RecordResult {
    uint32_t record_index = 0;
    RecordStatus status = RecordStatus::OK;
    uint8_t layout_selector = 0;  // 0 = base layout, k = alternate layout k-1
    uint32_t field_count = 0;
};

struct ConvertTiming {
    double input_read_seconds = 0.0;
    double transform_seconds = 0.0;
    double output_write_seconds = 0.0;
    double total_seconds = 0.0;
};

struct ConvertOptions {
    // Write the four binary/json outputs. When false only the in-memory
    // result is produced (used by tests and embedded callers).
    bool write_outputs = true;
};

struct BatchResult {
    BatchDescriptor descriptor;
    uint32_t processed_records = 0;
    uint32_t rejected_records = 0;
    uint64_t total_fields = 0;
    uint32_t plane_count = 0;

    // plane_count packed bytes per plane; planes are stored plane-major,
    // i.e. plane p occupies [p * ceil(record_count/8) ...].
    std::vector<uint8_t> planes;
    // Packed canonical bit stream (canonical bit 0 = output byte 0 bit 0).
    std::vector<uint8_t> gathered;
    std::vector<uint8_t> statuses;   // one RecordStatus byte per record
    std::vector<uint64_t> field_count_histogram;   // indexed by field count
    std::vector<uint64_t> field_width_histogram;   // indexed by bit width 0..24
    std::vector<RecordResult> records;              // one entry per record
    size_t peak_resident_bytes = 0;  // process RSS high water mark (best effort)
    ConvertTiming timing;

    // Random-access retrieval, index in [0, descriptor.record_count).
    uint8_t plane_bit(uint32_t record_index, uint32_t plane) const;
    uint32_t field_value(uint32_t record_index, std::size_t field_index) const;
    uint32_t field_bit_offset(uint32_t record_index,
                              std::size_t field_index) const;
    const std::vector<FieldLayout>& active_layout(uint32_t record_index) const;
    RecordStatus record_status(uint32_t record_index) const;
    std::size_t plane_stride_bytes() const {
        return (descriptor.record_count + 7u) / 8u;
    }
};

const char* status_name(RecordStatus status);
const char* bit_order_name(BitOrder order);

}  // namespace bitplane

#endif
