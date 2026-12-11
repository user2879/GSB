#include <algorithm>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "bitplane/convert.h"
#include "bitplane/descriptor.h"
#include "bitplane/encoding.h"
#include "gtest/gtest.h"

using namespace bitplane;

namespace {

struct PerfBatch {
    BatchDescriptor descriptor;
    std::string encoded_path;
    std::size_t frame_size;
};

BatchDescriptor make_perf_descriptor(bool sparse,
                                     uint32_t record_count) {
    BatchDescriptor descriptor;
    descriptor.record_count = record_count;
    if (sparse) {
        descriptor.fields.assign(32, FieldLayout{1});
    } else {
        const int widths[] = {1, 2, 3, 4, 8, 12, 16, 24, 1, 5};
        for (int width : widths) {
            descriptor.fields.push_back(
                FieldLayout{static_cast<uint8_t>(width)});
        }
    }
    descriptor.source_order = BitOrder::LSB_FIRST;
    descriptor.target_order = BitOrder::MSB_FIRST;
    descriptor.plane_count = descriptor.total_bits();
    return descriptor;
}

PerfBatch make_perf_batch(bool sparse, uint32_t record_count,
                          uint64_t seed) {
    PerfBatch batch;
    batch.descriptor = make_perf_descriptor(sparse, record_count);
    const uint32_t bits = batch.descriptor.plane_count;
    const std::size_t frame_size = 2u + (bits + 7u) / 8u;
    batch.frame_size = frame_size;
    batch.encoded_path =
        std::string(testing::TempDir()) +
        (sparse ? "/perf_sparse.bin" : "/perf_mixed.bin");

    RandomBits random(seed);
    std::vector<uint8_t> encoded(
        static_cast<std::size_t>(record_count) * frame_size, 0);
    std::vector<uint8_t> canonical(bits);
    const uint8_t widths[] = {8, 16, 32, 64};
    for (uint32_t record = 0; record < record_count; ++record) {
        const uint8_t word_width = widths[record % 4];
        for (uint32_t bit = 0; bit < bits; ++bit) {
            canonical[bit] = random.next_bit() ? 1u : 0u;
        }
        if (record == 0) {
            std::fill(canonical.begin(), canonical.end(), 0);
        } else if (record == 1) {
            std::fill(canonical.begin(), canonical.end(), 1);
        } else if (record == 2 && sparse) {
            std::fill(canonical.begin(), canonical.end(), 0);
            canonical[0] = 1;
        }
        std::vector<uint8_t> frame = build_frame(
            word_width, 0, canonical.data(), bits, BitOrder::LSB_FIRST);
        std::copy(frame.begin(), frame.end(),
                  encoded.begin() +
                      static_cast<std::size_t>(record) * frame_size);
    }
    std::ofstream out(batch.encoded_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(encoded.data()),
              static_cast<std::streamsize>(encoded.size()));
    return batch;
}

OutputPaths perf_outputs(const std::string& tag) {
    const std::string dir = testing::TempDir();
    return OutputPaths{dir + "/" + tag + ".planes",
                       dir + "/" + tag + ".gathered",
                       dir + "/" + tag + ".status",
                       dir + "/" + tag + ".summary.json"};
}

void assert_full_correctness(const BatchResult& result,
                             const PerfBatch& batch) {
    const uint32_t bits = batch.descriptor.plane_count;
    std::ifstream input(batch.encoded_path, std::ios::binary);
    std::vector<uint8_t> frame(batch.frame_size, 0);
    for (uint32_t record = 0; record < batch.descriptor.record_count;
         ++record) {
        input.read(reinterpret_cast<char*>(frame.data()),
                   static_cast<std::streamsize>(batch.frame_size));
        std::vector<uint8_t> canonical =
            unpack_payload(frame.data() + 2, bits, BitOrder::LSB_FIRST);
        for (uint32_t bit = 0; bit < bits; ++bit) {
            ASSERT_EQ(result.plane_bit(record, bits - 1u - bit),
                      canonical[bit]);
            const std::size_t gathered_index =
                static_cast<std::size_t>(record) * bits + bit;
            const uint8_t gathered_bit =
                (result.gathered[gathered_index / 8u] >>
                 (gathered_index % 8u)) &
                1u;
            ASSERT_EQ(gathered_bit, canonical[bit]);
        }
    }
}

double bytes_per_record(const BatchResult& result) {
    return static_cast<double>(result.planes.size() +
                               result.gathered.size() +
                               result.statuses.size()) /
           result.descriptor.record_count;
}

}  // namespace

TEST(PerformanceTest, SmallBatchFinishesWithin60Ms) {
    PerfBatch batch = make_perf_batch(false, 2000, 11);
    BatchResult result =
        convert_batch(batch.descriptor, batch.encoded_path,
                      perf_outputs("small"));
    EXPECT_EQ(result.rejected_records, 0u);
    assert_full_correctness(result, batch);
    EXPECT_LE(result.timing.total_seconds, 0.060);
}

TEST(PerformanceTest, LargeBatchMeetsTimeMemoryThroughputContract) {
    PerfBatch batch = make_perf_batch(false, 200000, 12);
    BatchResult result =
        convert_batch(batch.descriptor, batch.encoded_path,
                      perf_outputs("large"));
    EXPECT_EQ(result.rejected_records, 0u);
    assert_full_correctness(result, batch);

    const double seconds = result.timing.total_seconds;
    const double throughput = 200000.0 / seconds;
    const size_t rss = result.peak_resident_bytes;
    const size_t mib = 1024u * 1024u;

    EXPECT_LE(seconds, 1.6);
    if (rss <= 160u * mib) {
        EXPECT_GE(throughput, 120000.0);
    } else {
        EXPECT_LE(rss, 320u * mib);
        EXPECT_GE(throughput, 260000.0);
    }
}

TEST(PerformanceTest, SparseOneBitLayoutStaysWithinRelativeBounds) {
    PerfBatch mixed = make_perf_batch(false, 200000, 13);
    PerfBatch sparse = make_perf_batch(true, 200000, 14);

    BatchResult mixed_result =
        convert_batch(mixed.descriptor, mixed.encoded_path,
                      perf_outputs("mixed_perf"));
    BatchResult sparse_result =
        convert_batch(sparse.descriptor, sparse.encoded_path,
                      perf_outputs("sparse_perf"));

    assert_full_correctness(mixed_result, mixed);
    assert_full_correctness(sparse_result, sparse);
    EXPECT_GT(sparse_result.processed_records, 100000u);

    const double mixed_throughput =
        200000.0 / mixed_result.timing.total_seconds;
    const double sparse_throughput =
        200000.0 / sparse_result.timing.total_seconds;
    EXPECT_GE(sparse_throughput, 0.60 * mixed_throughput);

    EXPECT_LE(bytes_per_record(sparse_result),
              2.0 * bytes_per_record(mixed_result));
}
