#include "bitplane/convert.h"

#include "bitplane/encoding.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <ios>
#include <limits>
#include <sstream>

namespace bitplane {

namespace {

double elapsed_seconds(
    const std::chrono::steady_clock::time_point& begin,
    const std::chrono::steady_clock::time_point& end) {
    return std::chrono::duration<double>(end - begin).count();
}

void write_u32_le(std::ostream& out, uint32_t value) {
    uint8_t bytes[4] = {
        static_cast<uint8_t>(value),
        static_cast<uint8_t>(value >> 8),
        static_cast<uint8_t>(value >> 16),
        static_cast<uint8_t>(value >> 24)};
    out.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
}

const std::vector<FieldLayout>& select_layout(
    const BatchDescriptor& descriptor, uint8_t selector) {
    return selector == 0
               ? descriptor.fields
               : descriptor.alternate_layouts[selector - 1];
}

}  // namespace

size_t current_peak_rss_bytes() {
    std::ifstream status("/proc/self/status");
    std::string key;
    while (status >> key) {
        if (key == "VmHWM:") {
            size_t kilobytes = 0;
            status >> kilobytes;
            return kilobytes * 1024;
        }
        status.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    }
    return 0;
}

uint8_t BatchResult::plane_bit(uint32_t record_index,
                               uint32_t plane) const {
    const std::size_t offset =
        static_cast<std::size_t>(plane) * plane_stride_bytes() +
        record_index / 8u;
    return static_cast<uint8_t>(
        (planes[offset] >> (record_index % 8u)) & 1u);
}

RecordStatus BatchResult::record_status(uint32_t record_index) const {
    return static_cast<RecordStatus>(statuses[record_index]);
}

const std::vector<FieldLayout>& BatchResult::active_layout(
    uint32_t record_index) const {
    return select_layout(descriptor,
                         records[record_index].layout_selector);
}

uint32_t BatchResult::field_bit_offset(uint32_t record_index,
                                       std::size_t field_index) const {
    const std::vector<FieldLayout>& layout = active_layout(record_index);
    uint32_t offset = 0;
    for (std::size_t index = 0; index < field_index; ++index) {
        offset += layout[index].width;
    }
    return offset;
}

uint32_t BatchResult::field_value(uint32_t record_index,
                                  std::size_t field_index) const {
    const std::vector<FieldLayout>& layout = active_layout(record_index);
    const uint32_t begin = field_bit_offset(record_index, field_index);
    const uint32_t width = layout[field_index].width;
    const std::size_t base =
        static_cast<std::size_t>(record_index) * descriptor.plane_count;
    uint32_t value = 0;
    for (uint32_t bit = 0; bit < width; ++bit) {
        const std::size_t global = base + begin + bit;
        const uint8_t packed = gathered[global / 8u];
        if ((packed >> (global % 8u)) & 1u) {
            value |= (1u << bit);
        }
    }
    return value;
}

const char* status_name(RecordStatus status) {
    switch (status) {
        case RecordStatus::OK: return "OK";
        case RecordStatus::TRUNCATED: return "TRUNCATED";
        case RecordStatus::BAD_WORD_WIDTH: return "BAD_WORD_WIDTH";
        case RecordStatus::BAD_PADDING: return "BAD_PADDING";
        case RecordStatus::BAD_LAYOUT_SELECTOR: return "BAD_LAYOUT_SELECTOR";
    }
    return "UNKNOWN";
}

const char* bit_order_name(BitOrder order) {
    return order == BitOrder::LSB_FIRST ? "LSB_FIRST" : "MSB_FIRST";
}

namespace {

bool padding_clean(const uint8_t* payload, uint32_t bit_count,
                   BitOrder source_order) {
    const uint32_t remainder = bit_count % 8u;
    if (remainder == 0) return true;
    const uint8_t last = payload[(bit_count - 1u) / 8u];
    if (source_order == BitOrder::LSB_FIRST) {
        const uint8_t mask = static_cast<uint8_t>(0xFFu << remainder);
        return (last & mask) == 0;
    }
    const uint8_t mask = static_cast<uint8_t>(0xFFu >> remainder);
    return (last & mask) == 0;
}

void write_outputs(const BatchResult& result, const OutputPaths& paths) {
    const uint32_t record_count = result.descriptor.record_count;

    std::ofstream planes(paths.planes_path, std::ios::binary);
    write_u32_le(planes, 0x504E4231u);  // "BPN1"
    write_u32_le(planes, record_count);
    write_u32_le(planes, result.plane_count);
    planes.write(reinterpret_cast<const char*>(result.planes.data()),
                 static_cast<std::streamsize>(result.planes.size()));

    std::ofstream gathered(paths.gathered_path, std::ios::binary);
    write_u32_le(gathered, 0x47424231u);  // "BGB1"
    write_u32_le(gathered, record_count);
    write_u32_le(gathered, result.plane_count);
    gathered.write(reinterpret_cast<const char*>(result.gathered.data()),
                   static_cast<std::streamsize>(result.gathered.size()));

    std::ofstream statuses(paths.status_path, std::ios::binary);
    write_u32_le(statuses, 0x53544231u);  // "BST1"
    write_u32_le(statuses, record_count);
    statuses.write(reinterpret_cast<const char*>(result.statuses.data()),
                   static_cast<std::streamsize>(result.statuses.size()));

    std::ofstream summary(paths.summary_path);
    summary.setf(std::ios::fixed);
    summary.precision(6);
    summary << "{\n";
    summary << "  \"record_count\": " << record_count << ",\n";
    summary << "  \"processed_records\": " << result.processed_records
            << ",\n";
    summary << "  \"rejected_records\": " << result.rejected_records
            << ",\n";
    summary << "  \"total_fields\": " << result.total_fields << ",\n";
    summary << "  \"plane_count\": " << result.plane_count << ",\n";
    summary << "  \"source_order\": \""
            << bit_order_name(result.descriptor.source_order) << "\",\n";
    summary << "  \"target_order\": \""
            << bit_order_name(result.descriptor.target_order) << "\",\n";
    summary << "  \"status_counts\": {";
    bool first = true;
    for (int status = 0; status <= 4; ++status) {
        uint64_t count = 0;
        for (uint8_t value : result.statuses) {
            if (value == status) ++count;
        }
        if (!first) summary << ',';
        first = false;
        summary << "\n    \"" << status_name(static_cast<RecordStatus>(status))
                << "\": " << count;
    }
    summary << "\n  },\n";
    summary << "  \"field_count_histogram\": {";
    first = true;
    for (std::size_t count = 0; count < result.field_count_histogram.size();
         ++count) {
        if (result.field_count_histogram[count] == 0) continue;
        if (!first) summary << ',';
        first = false;
        summary << "\n    \"" << count << "\": "
                << result.field_count_histogram[count];
    }
    summary << "\n  },\n";
    summary << "  \"field_width_histogram\": {";
    first = true;
    for (std::size_t width = 0;
         width < result.field_width_histogram.size(); ++width) {
        if (result.field_width_histogram[width] == 0) continue;
        if (!first) summary << ',';
        first = false;
        summary << "\n    \"" << width << "\": "
                << result.field_width_histogram[width];
    }
    summary << "\n  },\n";
    summary << "  \"peak_resident_bytes\": " << result.peak_resident_bytes
            << ",\n";
    summary << "  \"elapsed_seconds\": "
            << result.timing.total_seconds << '\n';
    summary << "}\n";
}

}  // namespace

BatchResult convert_batch(const BatchDescriptor& descriptor,
                          const std::string& encoded_path,
                          const OutputPaths& paths,
                          const ConvertOptions& options) {
    const auto wall_begin = std::chrono::steady_clock::now();

    const uint32_t record_count = descriptor.record_count;
    const uint32_t plane_count = descriptor.plane_count;
    const uint32_t payload_bytes = (plane_count + 7u) / 8u;
    const std::size_t frame_size = static_cast<std::size_t>(2) + payload_bytes;
    const std::size_t plane_stride =
        static_cast<std::size_t>((record_count + 7u) / 8u);
    const std::size_t gathered_bytes =
        static_cast<std::size_t>(record_count) * plane_count / 8u + 1u;

    BatchResult result;
    result.descriptor = descriptor;
    result.plane_count = plane_count;
    result.planes.assign(plane_stride * plane_count, 0);
    result.gathered.assign(gathered_bytes, 0);
    result.statuses.assign(record_count,
                           static_cast<uint8_t>(RecordStatus::TRUNCATED));
    result.records.resize(record_count);
    result.field_count_histogram.assign(33, 0);
    result.field_width_histogram.assign(25, 0);

    auto read_begin = std::chrono::steady_clock::now();
    std::ifstream input(encoded_path, std::ios::binary | std::ios::ate);
    std::streamsize input_size = 0;
    if (input) {
        input_size = static_cast<std::streamsize>(input.tellg());
    }
    std::vector<uint8_t> encoded;
    if (input) {
        input.seekg(0, std::ios::beg);
        encoded.resize(static_cast<std::size_t>(input_size));
        input.read(reinterpret_cast<char*>(encoded.data()), input_size);
    }
    auto read_end = std::chrono::steady_clock::now();
    result.timing.input_read_seconds =
        elapsed_seconds(read_begin, read_end);

    auto transform_begin = std::chrono::steady_clock::now();
    const bool lsb_source =
        descriptor.source_order == BitOrder::LSB_FIRST;
    const bool lsb_target =
        descriptor.target_order == BitOrder::LSB_FIRST;

    for (uint32_t record = 0; record < record_count; ++record) {
        result.records[record].record_index = record;
        const std::size_t frame_offset =
            static_cast<std::size_t>(record) * frame_size;
        if (frame_offset + frame_size > encoded.size()) {
            result.records[record].status = RecordStatus::TRUNCATED;
            result.statuses[record] =
                static_cast<uint8_t>(RecordStatus::TRUNCATED);
            continue;
        }

        const uint8_t width_code_value = encoded[frame_offset];
        const uint8_t selector = encoded[frame_offset + 1];
        const uint8_t* payload = encoded.data() + frame_offset + 2;
        const uint8_t word_width = decode_width_code(width_code_value);

        RecordStatus status = RecordStatus::OK;
        if (word_width == 0) {
            status = RecordStatus::BAD_WORD_WIDTH;
        } else if (selector > descriptor.alternate_layouts.size()) {
            status = RecordStatus::BAD_LAYOUT_SELECTOR;
        } else if (!padding_clean(payload, plane_count,
                                  descriptor.source_order)) {
            status = RecordStatus::BAD_PADDING;
        }
        result.records[record].layout_selector =
            status == RecordStatus::OK ? selector : 0;
        result.records[record].status = status;
        result.statuses[record] = static_cast<uint8_t>(status);
        if (status != RecordStatus::OK) {
            continue;
        }

        const std::vector<FieldLayout>& layout =
            select_layout(descriptor, selector);
        const std::size_t gathered_base =
            static_cast<std::size_t>(record) * plane_count;

        for (uint32_t bit = 0; bit < plane_count; ++bit) {
            const uint8_t source_byte = payload[bit / 8u];
            const uint8_t shift = lsb_source
                                      ? static_cast<uint8_t>(bit % 8u)
                                      : static_cast<uint8_t>(7 - (bit % 8u));
            const uint8_t value =
                static_cast<uint8_t>((source_byte >> shift) & 1u);

            const std::size_t gathered_index = gathered_base + bit;
            result.gathered[gathered_index / 8u] |= static_cast<uint8_t>(
                value << (gathered_index % 8u));

            const uint32_t target_plane =
                lsb_target ? bit : (plane_count - 1u - bit);
            if (value) {
                result.planes[static_cast<std::size_t>(target_plane) *
                                  plane_stride +
                              record / 8u] |=
                    static_cast<uint8_t>(1u << (record % 8u));
            }
        }

        ++result.processed_records;
        result.total_fields += layout.size();
        result.field_count_histogram[layout.size()] += 1;
        for (const FieldLayout& field : layout) {
            result.field_width_histogram[field.width] += 1;
        }
    }
    result.rejected_records = record_count - result.processed_records;
    auto transform_end = std::chrono::steady_clock::now();
    result.timing.transform_seconds =
        elapsed_seconds(transform_begin, transform_end);

    result.peak_resident_bytes = current_peak_rss_bytes();
    auto wall_end = std::chrono::steady_clock::now();
    result.timing.total_seconds = elapsed_seconds(wall_begin, wall_end);
    if (options.write_outputs) {
        auto write_begin = std::chrono::steady_clock::now();
        write_outputs(result, paths);
        auto write_end = std::chrono::steady_clock::now();
        result.timing.output_write_seconds =
            elapsed_seconds(write_begin, write_end);
        // Include output writing in the end-to-end total.
        result.timing.total_seconds +=
            result.timing.output_write_seconds;
    }
    return result;
}
}  // namespace bitplane
