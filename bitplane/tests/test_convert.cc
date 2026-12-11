#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "bitplane/convert.h"
#include "bitplane/descriptor.h"
#include "bitplane/encoding.h"
#include "gtest/gtest.h"

using namespace bitplane;

namespace {

std::string temp_path(const std::string& name) {
    return std::string(testing::TempDir()) + "/" + name;
}

std::string make_descriptor_text(const std::vector<int>& widths,
                                 BitOrder source_order,
                                 BitOrder target_order,
                                 uint32_t record_count) {
    std::string body = "record_count " +
                       std::to_string(record_count) + "\nfields";
    for (int width : widths) body += " " + std::to_string(width);
    body += std::string("\nsource_order ") + bit_order_name(source_order);
    body += std::string("\ntarget_order ") + bit_order_name(target_order);
    uint32_t total = 0;
    for (int width : widths) total += static_cast<uint32_t>(width);
    body += "\nplane_count " + std::to_string(total) + "\n";
    return body;
}

OutputPaths test_outputs(const std::string& tag) {
    return OutputPaths{temp_path(tag + ".planes"),
                       temp_path(tag + ".gathered"),
                       temp_path(tag + ".status"),
                       temp_path(tag + ".summary.json")};
}

uint32_t fitting_word_width(uint32_t total_bits) {
    const uint32_t byte_width = (total_bits + 7u) / 8u;
    if (byte_width <= 1) return 8;
    if (byte_width <= 2) return 16;
    if (byte_width <= 4) return 32;
    return 64u;
}

struct BuiltBatch {
    BatchDescriptor descriptor;
    std::vector<std::vector<uint8_t>> canonical;  // per record, canonical bits
    std::vector<uint8_t> encoded;
    std::size_t frame_size;
};

BuiltBatch build_batch(
    const std::vector<int>& widths, uint32_t record_count,
    BitOrder source_order = BitOrder::LSB_FIRST,
    BitOrder target_order = BitOrder::MSB_FIRST, uint64_t seed = 1234) {
    BuiltBatch batch;
    const std::string text =
        make_descriptor_text(widths, source_order, target_order,
                             record_count);
    const std::string desc_path = temp_path("conv.desc");
    std::ofstream(desc_path) << text;
    batch.descriptor = load_descriptor(desc_path);

    const uint32_t bits = batch.descriptor.plane_count;
    const uint32_t payload_bytes = (bits + 7u) / 8u;
    batch.frame_size = 2u + payload_bytes;
    RandomBits random(seed);
    const uint32_t word_width = fitting_word_width(bits);

    batch.canonical.resize(record_count,
                           std::vector<uint8_t>(bits, 0));
    for (uint32_t record = 0; record < record_count; ++record) {
        for (uint32_t bit = 0; bit < bits; ++bit) {
            batch.canonical[record][bit] = random.next_bit() ? 1u : 0u;
        }
    }
    for (uint32_t record = 0; record < record_count; ++record) {
        std::vector<uint8_t> frame = build_frame(
            word_width, 0, batch.canonical[record].data(), bits,
            source_order);
        batch.encoded.insert(batch.encoded.end(), frame.begin(), frame.end());
    }
    return batch;
}

void write_encoded(const std::string& path,
                   const std::vector<uint8_t>& encoded) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(encoded.data()),
              static_cast<std::streamsize>(encoded.size()));
}

void expect_planes_and_gathered_match(
    const BatchResult& result, const BuiltBatch& batch) {
    const uint32_t bits = batch.descriptor.plane_count;
    const bool lsb_target =
        batch.descriptor.target_order == BitOrder::LSB_FIRST;
    for (uint32_t record = 0; record < batch.descriptor.record_count;
         ++record) {
        ASSERT_EQ(result.record_status(record), RecordStatus::OK);
        for (uint32_t bit = 0; bit < bits; ++bit) {
            const uint32_t target_plane =
                lsb_target ? bit : (bits - 1u - bit);
            EXPECT_EQ(result.plane_bit(record, target_plane),
                      batch.canonical[record][bit])
                << "record=" << record << " bit=" << bit;
            const std::size_t gathered_index =
                static_cast<std::size_t>(record) * bits + bit;
            const uint8_t gathered_bit =
                (result.gathered[gathered_index / 8u] >>
                 (gathered_index % 8u)) &
                1u;
            EXPECT_EQ(gathered_bit, batch.canonical[record][bit]);
        }
    }
}

}  // namespace

class OrderMappingTest
    : public ::testing::TestWithParam<std::tuple<BitOrder, BitOrder>> {};

TEST_P(OrderMappingTest, EveryBitLandsOnDeclaredPlane) {
    const BitOrder source = std::get<0>(GetParam());
    const BitOrder target = std::get<1>(GetParam());
    const std::vector<int> widths = {1, 2, 3, 4, 8, 12, 16, 24, 1, 5};
    BuiltBatch batch = build_batch(widths, 64, source, target);
    const std::string encoded_path = temp_path("order.bin");
    write_encoded(encoded_path, batch.encoded);
    BatchResult result = convert_batch(
        batch.descriptor, encoded_path, test_outputs("order"),
        ConvertOptions{false});

    EXPECT_EQ(result.plane_count, batch.descriptor.plane_count);
    EXPECT_EQ(result.planes.size(),
              result.plane_stride_bytes() * result.plane_count);
    expect_planes_and_gathered_match(result, batch);
}

INSTANTIATE_TEST_SUITE_P(
    AllOrderCombinations, OrderMappingTest,
    ::testing::Values(std::make_tuple(BitOrder::LSB_FIRST,
                                      BitOrder::LSB_FIRST),
                      std::make_tuple(BitOrder::LSB_FIRST,
                                      BitOrder::MSB_FIRST),
                      std::make_tuple(BitOrder::MSB_FIRST,
                                      BitOrder::LSB_FIRST),
                      std::make_tuple(BitOrder::MSB_FIRST,
                                      BitOrder::MSB_FIRST)));

TEST(ConvertTest, BoundaryRecordsAreNotSkipped) {
    const std::vector<int> widths = {1, 1, 1, 1};
    BuiltBatch batch = build_batch(widths, 8, BitOrder::LSB_FIRST,
                                   BitOrder::LSB_FIRST, 99);
    const uint32_t bits = 4;
    std::fill(batch.canonical[0].begin(), batch.canonical[0].end(), 0);
    std::fill(batch.canonical[1].begin(), batch.canonical[1].end(), 1);
    std::fill(batch.canonical[2].begin(), batch.canonical[2].end(), 0);
    batch.canonical[2][0] = 1;  // only one 1-bit field
    std::fill(batch.canonical[3].begin(), batch.canonical[3].end(), 0);
    batch.canonical[3][3] = 1;

    batch.encoded.clear();
    for (uint32_t record = 0; record < 8; ++record) {
        std::vector<uint8_t> frame = build_frame(
            8, 0, batch.canonical[record].data(), bits, BitOrder::LSB_FIRST);
        batch.encoded.insert(batch.encoded.end(), frame.begin(), frame.end());
    }
    const std::string encoded_path = temp_path("boundary.bin");
    write_encoded(encoded_path, batch.encoded);
    BatchResult result = convert_batch(
        batch.descriptor, encoded_path, test_outputs("boundary"),
        ConvertOptions{false});

    EXPECT_EQ(result.processed_records, 8u);
    expect_planes_and_gathered_match(result, batch);
    for (uint32_t plane = 0; plane < bits; ++plane) {
        EXPECT_EQ(result.plane_bit(0, plane), 0u);
        EXPECT_EQ(result.plane_bit(1, plane), 1u);
    }
    EXPECT_EQ(result.plane_bit(2, 0), 1u);
    EXPECT_EQ(result.plane_bit(2, 1), 0u);
}

TEST(ConvertTest, FieldWidthSumEqualsWordWidthIsSupported) {
    // 8 bits total, exact fit into an 8-bit encoded word.
    const std::vector<int> widths = {1, 2, 2, 3};
    auto build = build_batch(widths, 16, BitOrder::MSB_FIRST,
                             BitOrder::MSB_FIRST, 7);
    const std::string encoded_path = temp_path("exact.bin");
    write_encoded(encoded_path, build.encoded);
    BatchResult result = convert_batch(
        build.descriptor, encoded_path, test_outputs("exact"),
        ConvertOptions{false});
    expect_planes_and_gathered_match(result, build);
}

TEST(ConvertTest, MixedWordWidthsWithinOneBatch) {
    const std::vector<int> widths = {1, 2, 3, 4, 8, 12, 16, 24};
    BuiltBatch batch = build_batch(widths, 40, BitOrder::LSB_FIRST,
                                   BitOrder::LSB_FIRST, 55);
    const uint32_t bits = batch.descriptor.plane_count;
    const uint8_t widths_code[] = {8, 16, 32, 64};
    const uint32_t min_width = fitting_word_width(bits);
    for (uint32_t record = 0; record < 40; ++record) {
        uint32_t word_width = widths_code[record % 4];
        if (word_width < min_width) word_width = min_width;
        const std::size_t offset = record * batch.frame_size;
        batch.encoded[offset] = width_code(word_width);
    }
    const std::string encoded_path = temp_path("mixed_width.bin");
    write_encoded(encoded_path, batch.encoded);
    BatchResult result = convert_batch(
        batch.descriptor, encoded_path, test_outputs("mixed_width"),
        ConvertOptions{false});
    EXPECT_EQ(result.rejected_records, 0u);
    expect_planes_and_gathered_match(result, batch);
}

TEST(ConvertTest, IncompatibleRecordsAreRejectedAndSeparated) {
    const std::vector<int> widths = {1, 2, 3, 4};  // 10 bits, 2 payload bytes
    BuiltBatch batch = build_batch(widths, 6, BitOrder::LSB_FIRST,
                                   BitOrder::LSB_FIRST, 21);
    const uint32_t bits = 10;
    // record 1: unknown width code; record 3: another unknown code;
    // record 4: padding bit set inside the payload.
    batch.encoded[1 * batch.frame_size] = 99;
    batch.encoded[3 * batch.frame_size] = 42;
    batch.encoded[4 * batch.frame_size + 2 + 1] = 0x80;

    const std::string encoded_path = temp_path("reject.bin");
    write_encoded(encoded_path, batch.encoded);
    BatchResult result = convert_batch(
        batch.descriptor, encoded_path, test_outputs("reject"),
        ConvertOptions{false});

    EXPECT_EQ(result.processed_records, 3u);
    EXPECT_EQ(result.rejected_records, 3u);
    EXPECT_EQ(result.record_status(0), RecordStatus::OK);
    EXPECT_EQ(result.record_status(1), RecordStatus::BAD_WORD_WIDTH);
    EXPECT_EQ(result.record_status(2), RecordStatus::OK);
    EXPECT_EQ(result.record_status(3), RecordStatus::BAD_WORD_WIDTH);
    EXPECT_EQ(result.record_status(4), RecordStatus::BAD_PADDING);
    EXPECT_EQ(result.record_status(5), RecordStatus::OK);

    // Rejected records contribute no set bits anywhere in the planes.
    const uint32_t rejected[] = {1, 3, 4};
    for (uint32_t record : rejected) {
        for (uint32_t plane = 0; plane < bits; ++plane) {
            EXPECT_EQ(result.plane_bit(record, plane), 0u);
        }
    }
    // Neighboring accepted record indices keep their exact content.
    const uint32_t accepted[] = {0, 2, 5};
    for (uint32_t record : accepted) {
        for (uint32_t bit = 0; bit < bits; ++bit) {
            EXPECT_EQ(result.plane_bit(record, bit),
                      batch.canonical[record][bit]);
            const std::size_t gathered_index =
                static_cast<std::size_t>(record) * bits + bit;
            const uint8_t gathered_bit =
                (result.gathered[gathered_index / 8u] >>
                 (gathered_index % 8u)) &
                1u;
            EXPECT_EQ(gathered_bit, batch.canonical[record][bit]);
        }
    }

    uint64_t status_total = 0;
    for (uint8_t status : result.statuses) {
        if (status != static_cast<uint8_t>(RecordStatus::OK)) {
            ++status_total;
        }
    }
    EXPECT_EQ(status_total, result.rejected_records);
}

TEST(ConvertTest, TruncatedTailRecordsAreMarkedNotReadPastEof) {
    const std::vector<int> widths = {1, 2, 3, 4};
    BuiltBatch batch = build_batch(widths, 5, BitOrder::LSB_FIRST,
                                   BitOrder::LSB_FIRST, 31);
    batch.encoded.resize(batch.frame_size * 4 + 1);  // last frame cut short
    const std::string encoded_path = temp_path("trunc.bin");
    write_encoded(encoded_path, batch.encoded);
    BatchResult result = convert_batch(
        batch.descriptor, encoded_path, test_outputs("trunc"),
        ConvertOptions{false});
    EXPECT_EQ(result.processed_records, 4u);
    EXPECT_EQ(result.record_status(4), RecordStatus::TRUNCATED);
    EXPECT_EQ(result.rejected_records, 1u);
}

TEST(ConvertTest, RandomAccessRetrievalMatchesBatchPlanes) {
    const std::vector<int> widths = {2, 3, 5, 7, 11, 1};
    BuiltBatch batch = build_batch(widths, 50, BitOrder::MSB_FIRST,
                                   BitOrder::MSB_FIRST, 41);
    const std::string encoded_path = temp_path("retrieve.bin");
    write_encoded(encoded_path, batch.encoded);
    BatchResult result = convert_batch(
        batch.descriptor, encoded_path, test_outputs("retrieve"),
        ConvertOptions{false});

    const uint32_t bits = batch.descriptor.plane_count;
    for (uint32_t record = 0; record < 50; ++record) {
        uint32_t offset = 0;
        for (std::size_t field = 0; field < widths.size(); ++field) {
            EXPECT_EQ(result.field_bit_offset(record, field), offset);
            uint32_t expected = 0;
            for (int bit = 0; bit < widths[field]; ++bit) {
                expected |= static_cast<uint32_t>(
                    batch.canonical[record][offset + bit]) << bit;
            }
            EXPECT_EQ(result.field_value(record, field), expected);
            offset += static_cast<uint32_t>(widths[field]);
        }
        for (uint32_t plane = 0; plane < bits; ++plane) {
            const uint32_t canonical_bit =
                batch.descriptor.target_order == BitOrder::LSB_FIRST
                    ? plane
                    : (bits - 1u - plane);
            EXPECT_EQ(result.plane_bit(record, plane),
                      batch.canonical[record][canonical_bit]);
        }
    }
}

TEST(ConvertTest, SummaryTotalsEqualPerRecordResults) {
    const std::vector<int> widths = {1, 2, 3, 4, 5};
    BuiltBatch batch = build_batch(widths, 100, BitOrder::LSB_FIRST,
                                   BitOrder::MSB_FIRST, 61);
    batch.encoded[10 * batch.frame_size] = 7;  // reject one record
    batch.encoded[20 * batch.frame_size] = 7;  // reject another
    const std::string encoded_path = temp_path("summary.bin");
    write_encoded(encoded_path, batch.encoded);
    BatchResult result = convert_batch(
        batch.descriptor, encoded_path, test_outputs("summary"),
        ConvertOptions{false});

    uint64_t per_record_fields = 0;
    uint32_t processed = 0;
    for (uint32_t record = 0; record < 100; ++record) {
        if (result.record_status(record) == RecordStatus::OK) {
            ++processed;
            per_record_fields +=
                result.active_layout(record).size();
        }
    }
    EXPECT_EQ(processed, result.processed_records);
    EXPECT_EQ(per_record_fields, result.total_fields);
    uint64_t histogram_fields = 0;
    for (uint64_t count : result.field_count_histogram) {
        histogram_fields += count;
    }
    EXPECT_EQ(histogram_fields, result.processed_records);
    uint64_t width_total = 0;
    for (uint64_t count : result.field_width_histogram) width_total += count;
    EXPECT_EQ(width_total, result.total_fields);
    EXPECT_EQ(result.field_count_histogram[widths.size()],
              result.processed_records);
    EXPECT_EQ(result.plane_count, batch.descriptor.plane_count);
}

TEST(ConvertTest, AlternateLayoutSelectorIsHonoredAndRejectedWhenUnknown) {
    const std::vector<int> base = {1, 2, 3, 4};
    const std::vector<int> alternate = {2, 2, 3, 3};
    std::string body = make_descriptor_text(
        base, BitOrder::LSB_FIRST, BitOrder::LSB_FIRST, 6);
    body += "layout 1 2 2 3 3\n";
    const std::string desc_path = temp_path("alt.desc");
    std::ofstream(desc_path) << body;
    BatchDescriptor descriptor = load_descriptor(desc_path);
    const uint32_t bits = descriptor.plane_count;
    RandomBits random(7);
    std::vector<uint8_t> encoded;
    std::vector<std::vector<uint8_t>> canonical(
        6, std::vector<uint8_t>(bits, 0));
    for (uint32_t record = 0; record < 6; ++record) {
        for (uint32_t bit = 0; bit < bits; ++bit) {
            canonical[record][bit] = random.next_bit() ? 1u : 0u;
        }
        uint8_t selector = 0;
        if (record == 1 || record == 4) selector = 1;
        if (record == 5) selector = 2;  // undeclared selector
        std::vector<uint8_t> frame = build_frame(
            16, selector, canonical[record].data(), bits,
            BitOrder::LSB_FIRST);
        encoded.insert(encoded.end(), frame.begin(), frame.end());
    }
    const std::string encoded_path = temp_path("alt.bin");
    write_encoded(encoded_path, encoded);
    BatchResult result = convert_batch(
        descriptor, encoded_path, test_outputs("alt"),
        ConvertOptions{false});

    EXPECT_EQ(result.record_status(5),
              RecordStatus::BAD_LAYOUT_SELECTOR);
    EXPECT_EQ(result.processed_records, 5u);
    EXPECT_EQ(result.records[1].layout_selector, 1);
    EXPECT_EQ(result.active_layout(1).size(), alternate.size());
    for (uint32_t record = 0; record < 5; ++record) {
        for (uint32_t bit = 0; bit < bits; ++bit) {
            EXPECT_EQ(result.plane_bit(record, bit),
                      canonical[record][bit]);
        }
    }
}

TEST(ConvertTest, RandomizedPropertyTestAcrossLayoutsAndOrders) {
    RandomBits scenario_random(20261212);
    for (int scenario = 0; scenario < 40; ++scenario) {
        const uint32_t field_count = 4 + scenario_random.uniform(29);
        std::vector<int> widths;
        widths.reserve(field_count);
        uint32_t total = 0;
        for (uint32_t field = 0; field < field_count; ++field) {
            const int width = 1 + scenario_random.uniform(24);
            widths.push_back(width);
            total += static_cast<uint32_t>(width);
            if (total >= 768) break;
        }
        const BitOrder source = scenario_random.next_bit()
                                    ? BitOrder::MSB_FIRST
                                    : BitOrder::LSB_FIRST;
        const BitOrder target = scenario_random.next_bit()
                                    ? BitOrder::MSB_FIRST
                                    : BitOrder::LSB_FIRST;
        const uint32_t record_count = 30 + scenario_random.uniform(70);
        BuiltBatch batch =
            build_batch(widths, record_count, source, target,
                        scenario_random.next_u64());
        const std::string encoded_path = temp_path("prop.bin");
        write_encoded(encoded_path, batch.encoded);
        BatchResult result = convert_batch(
            batch.descriptor, encoded_path, test_outputs("prop"),
            ConvertOptions{false});
        ASSERT_EQ(result.rejected_records, 0u);
        expect_planes_and_gathered_match(result, batch);
        ASSERT_EQ(result.planes.size(),
                  result.plane_stride_bytes() * result.plane_count);
    }
}

TEST(ConvertTest, MsbPaddingBitsAreRejected) {
    const std::vector<int> widths = {1, 2, 3, 4};  // 10 bits
    BuiltBatch batch = build_batch(widths, 2, BitOrder::MSB_FIRST,
                                   BitOrder::MSB_FIRST, 8);
    // MSB-first: padding occupies the low bits of the last payload byte.
    batch.encoded[batch.frame_size + 3] = 0x01;
    const std::string encoded_path = temp_path("msb_pad.bin");
    write_encoded(encoded_path, batch.encoded);
    BatchResult result = convert_batch(
        batch.descriptor, encoded_path, test_outputs("msb_pad"),
        ConvertOptions{false});
    EXPECT_EQ(result.record_status(0), RecordStatus::OK);
    EXPECT_EQ(result.record_status(1), RecordStatus::BAD_PADDING);
}

TEST(ConvertTest, OutputFilesContainDeclaredCounts) {
    const std::vector<int> widths = {1, 2, 3, 4};
    BuiltBatch batch = build_batch(widths, 12, BitOrder::LSB_FIRST,
                                   BitOrder::MSB_FIRST, 90);
    const std::string encoded_path = temp_path("files.bin");
    write_encoded(encoded_path, batch.encoded);
    const OutputPaths paths = test_outputs("files");
    BatchResult result =
        convert_batch(batch.descriptor, encoded_path, paths);

    const auto read_header = [](const std::string& path) {
        std::ifstream input(path, std::ios::binary);
        uint8_t magic[4];
        uint32_t count = 0;
        input.read(reinterpret_cast<char*>(magic), 4);
        input.read(reinterpret_cast<char*>(&count), 4);
        return std::make_pair(
            std::string(reinterpret_cast<char*>(magic), 4), count);
    };
    EXPECT_EQ(read_header(paths.planes_path).first,
              std::string("\x31\x42\x4e\x50", 4));
    EXPECT_EQ(read_header(paths.planes_path).second, 12u);
    EXPECT_EQ(read_header(paths.gathered_path).second, 12u);
    EXPECT_EQ(read_header(paths.status_path).second, 12u);
    std::ifstream summary(paths.summary_path);
    std::string body((std::istreambuf_iterator<char>(summary)),
                     std::istreambuf_iterator<char>());
    EXPECT_NE(body.find("\"processed_records\": 12"), std::string::npos);
    EXPECT_NE(body.find("\"rejected_records\": 0"), std::string::npos);
}
