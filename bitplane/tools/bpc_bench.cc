#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "bitplane/convert.h"
#include "bitplane/descriptor.h"
#include "bitplane/encoding.h"

using namespace bitplane;

namespace {

BatchDescriptor make_descriptor(const std::string& kind,
                                uint32_t record_count) {
    BatchDescriptor descriptor;
    descriptor.record_count = record_count;
    if (kind == "sparse") {
        // 32 one-bit fields: every field has width 1.
        descriptor.fields.assign(32, FieldLayout{1});
    } else {
        const int widths[] = {1, 2, 3, 4, 8, 12, 16, 24, 1, 5};
        for (int width : widths) {
            descriptor.fields.push_back(FieldLayout{
                static_cast<uint8_t>(width)});
        }
    }
    descriptor.source_order = BitOrder::LSB_FIRST;
    descriptor.target_order = BitOrder::MSB_FIRST;
    descriptor.plane_count = descriptor.total_bits();
    return descriptor;
}

std::string build_encoded(const BatchDescriptor& descriptor,
                          const std::string& path, uint64_t seed) {
    RandomBits random(seed);
    const uint32_t bits = descriptor.plane_count;
    const uint32_t payload_bytes = (bits + 7u) / 8u;
    const std::size_t frame_size = 2u + payload_bytes;
    const uint8_t word_widths[] = {8, 16, 32, 64};

    std::vector<uint8_t> encoded(
        static_cast<std::size_t>(descriptor.record_count) * frame_size, 0);
    std::vector<uint8_t> canonical(bits);
    for (uint32_t record = 0; record < descriptor.record_count; ++record) {
        const uint8_t word_width = word_widths[record % 4];
        for (uint32_t bit = 0; bit < bits; ++bit) {
            canonical[bit] = random.next_bit() ? 1u : 0u;
        }
        // Boundary records: all-zero, all-one, single 1-bit field.
        if (record == 0) {
            std::fill(canonical.begin(), canonical.end(), 0);
        } else if (record == 1) {
            std::fill(canonical.begin(), canonical.end(), 1);
        } else if (record == 2 && !descriptor.fields.empty() &&
                   descriptor.fields.front().width == 1) {
            std::fill(canonical.begin(), canonical.end(), 0);
            canonical[0] = 1;
        }
        std::vector<uint8_t> frame =
            build_frame(word_width, 0, canonical.data(), bits,
                        descriptor.source_order);
        std::copy(frame.begin(), frame.end(),
                  encoded.begin() +
                      static_cast<std::size_t>(record) * frame_size);
    }
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(encoded.data()),
              static_cast<std::streamsize>(encoded.size()));
    return path;
}

bool verify(const BatchResult& result, const std::string& encoded_path) {
    const BatchDescriptor& descriptor = result.descriptor;
    const uint32_t bits = descriptor.plane_count;
    const uint32_t payload_bytes = (bits + 7u) / 8u;
    const std::size_t frame_size = 2u + payload_bytes;
    std::ifstream input(encoded_path, std::ios::binary);
    std::vector<uint8_t> encoded(frame_size, 0);

    for (uint32_t record = 0; record < descriptor.record_count; ++record) {
        input.read(reinterpret_cast<char*>(encoded.data()),
                   static_cast<std::streamsize>(frame_size));
        if (result.record_status(record) != RecordStatus::OK) continue;
        std::vector<uint8_t> canonical =
            unpack_payload(encoded.data() + 2, bits,
                           descriptor.source_order);
        for (uint32_t bit = 0; bit < bits; ++bit) {
            const uint32_t target_plane =
                descriptor.target_order == BitOrder::LSB_FIRST
                    ? bit
                    : (bits - 1u - bit);
            if (result.plane_bit(record, target_plane) != canonical[bit]) {
                return false;
            }
            const std::size_t gathered_index =
                static_cast<std::size_t>(record) * bits + bit;
            const uint8_t gathered_bit =
                (result.gathered[gathered_index / 8u] >>
                 (gathered_index % 8u)) &
                1u;
            if (gathered_bit != canonical[bit]) return false;
        }
        const std::vector<FieldLayout>& layout =
            result.active_layout(record);
        uint32_t offset = 0;
        for (std::size_t field = 0; field < layout.size(); ++field) {
            if (result.field_bit_offset(record, field) != offset) {
                return false;
            }
            uint32_t expected = 0;
            for (uint32_t bit = 0; bit < layout[field].width; ++bit) {
                expected |= static_cast<uint32_t>(
                    canonical[offset + bit]) << bit;
            }
            if (result.field_value(record, field) != expected) return false;
            offset += layout[field].width;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "usage: " << argv[0]
                  << " <mixed|sparse> <record_count> <workdir>\n";
        return 2;
    }
    const std::string kind = argv[1];
    const uint32_t record_count = static_cast<uint32_t>(
        std::stoul(argv[2]));
    const std::string workdir = argv[3];

    BatchDescriptor descriptor = make_descriptor(kind, record_count);
    const std::string base = workdir + "/bench_" + kind;
    const std::string encoded_path = base + ".bin";
    build_encoded(descriptor, encoded_path, 0xA5A5C3C3ULL);

    OutputPaths paths{base + ".planes", base + ".gathered",
                      base + ".status", base + ".summary.json"};
    BatchResult result = convert_batch(descriptor, encoded_path, paths);
    const bool correct = verify(result, encoded_path);

    const double throughput =
        record_count / std::max(result.timing.total_seconds, 1e-9);
    const double bytes_per_record =
        static_cast<double>(result.planes.size() + result.gathered.size() +
                            result.statuses.size()) /
        record_count;

    std::printf(
        "kind=%s records=%u processed=%u rejected=%u bits=%u "
        "elapsed=%.4fs throughput=%.0f rec/s rss=%.2f MiB "
        "bytes_per_record=%.3f correct=%d\n",
        kind.c_str(), record_count, result.processed_records,
        result.rejected_records, result.plane_count,
        result.timing.total_seconds, throughput,
        result.peak_resident_bytes / (1024.0 * 1024.0), bytes_per_record,
        correct ? 1 : 0);
    return correct ? 0 : 1;
}
