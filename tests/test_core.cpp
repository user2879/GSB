#include "calbatch/archive.hpp"
#include "calbatch/format.hpp"
#include "calbatch/ledger.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                            \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(condition)) {                                                        \
            ++g_failures;                                                           \
            std::cerr << "CHECK FAILED " << __FILE__ << ':' << __LINE__ << ": "      \
                      << #condition << '\n';                                         \
        }                                                                           \
    } while (0)

using calbatch::kRecordSize;
using calbatch::RecordFramer;
using calbatch::encodeRecord;
using calbatch::decodeRecord;

std::array<double, 5> makeMeasurements(double base) {
    return {base + 1.0, base + 2.0, base + 3.0, base + 4.0, base + 5.0};
}

void testEncodeDecodeRoundTrip() {
    const std::array<double, 5> values = {12.5, -3.25, 100.0, 0.015625, -42.875};
    const auto bytes = encodeRecord(4242, 77, 9001, values, 0x0007, 5, 0x12345678u);

    CHECK(bytes.size() == 64);
    CHECK(std::memcmp(bytes.data(), "CAL6", 4) == 0);

    const auto view = decodeRecord(bytes.data());
    CHECK(view.magic_ok);
    CHECK(view.station_id == 4242);
    CHECK(view.batch_id == 77);
    CHECK(view.sequence == 9001);
    CHECK(view.flags == 0x0007);
    CHECK(view.sample_count == 5);
    CHECK(view.quality == 0x12345678u);
    for (std::size_t i = 0; i < 5; ++i) {
        CHECK(view.measurements[i] == values[i]);
    }
    CHECK(!view.zero_measurements);

    const auto zero_bytes = encodeRecord(1, 2, 3, std::array<double, 5>{});
    const auto zero_view = decodeRecord(zero_bytes.data());
    CHECK(zero_view.zero_measurements);
    CHECK(calbatch::measurementPayloadIsZero(zero_bytes.data()));
}

struct EmittedBlock {
    uint64_t offset;
    std::vector<uint8_t> bytes;
};

void testFramerFixedChunkSizes() {
    constexpr std::size_t kRecordCount = 10;
    std::vector<uint8_t> stream;
    stream.reserve(kRecordCount * kRecordSize + 37);
    for (std::size_t i = 0; i < kRecordCount; ++i) {
        const auto record = encodeRecord(1000u + static_cast<uint32_t>(i % 2),
                                         2000u + static_cast<uint32_t>(i % 3),
                                         static_cast<uint32_t>(i),
                                         makeMeasurements(static_cast<double>(i)));
        stream.insert(stream.end(), record.begin(), record.end());
    }
    const auto tail_source = encodeRecord(9090, 8080, 42, makeMeasurements(7.0));
    stream.insert(stream.end(), tail_source.begin(), tail_source.begin() + 37);

    RecordFramer whole;
    std::vector<EmittedBlock> whole_emitted;
    whole.feed(stream.data(), stream.size(), 0,
               [&](const uint8_t* data, uint64_t offset) {
                   whole_emitted.push_back({offset, std::vector<uint8_t>(data, data + kRecordSize)});
               });
    CHECK(whole_emitted.size() == kRecordCount);
    CHECK(whole.pendingLength() == 37);
    CHECK(whole.pendingStart() == kRecordCount * kRecordSize);

    for (std::size_t chunk = 1; chunk <= 160; ++chunk) {
        RecordFramer framer;
        std::vector<EmittedBlock> emitted;
        for (std::size_t position = 0; position < stream.size();) {
            const std::size_t length = std::min(chunk, stream.size() - position);
            framer.feed(stream.data() + position, length, position,
                       [&](const uint8_t* data, uint64_t offset) {
                           emitted.push_back({offset, std::vector<uint8_t>(data, data + kRecordSize)});
                       });
            position += length;
        }
        CHECK(emitted.size() == kRecordCount);
        CHECK(framer.pendingLength() == 37);
        CHECK(framer.pendingStart() == kRecordCount * kRecordSize);
        for (std::size_t i = 0; i < emitted.size(); ++i) {
            CHECK(emitted[i].offset == i * kRecordSize);
            CHECK(std::memcmp(emitted[i].bytes.data(),
                               stream.data() + i * kRecordSize, kRecordSize) == 0);
        }
    }
}

void testFramerRandomSplits() {
    constexpr std::size_t kRecordCount = 37;
    std::vector<uint8_t> stream;
    for (std::size_t i = 0; i < kRecordCount; ++i) {
        const auto record = encodeRecord(
            5000u + static_cast<uint32_t>(i % 4), 6000u + static_cast<uint32_t>(i % 7),
            static_cast<uint32_t>(i * 13), makeMeasurements(static_cast<double>(i) * 0.5));
        stream.insert(stream.end(), record.begin(), record.end());
    }
    const auto tail = encodeRecord(7, 8, 9, makeMeasurements(11.0));
    const std::size_t tail_len = 1 + (std::hash<std::size_t>{}(stream.size()) % 63);
    stream.insert(stream.end(), tail.begin(), tail.begin() + tail_len);

    std::mt19937 rng(20261212u);
    for (int trial = 0; trial < 300; ++trial) {
        RecordFramer framer;
        std::vector<EmittedBlock> emitted;
        std::size_t position = 0;
        while (position < stream.size()) {
            std::size_t chunk = 1 + rng() % 129;
            if (trial % 17 == 0) chunk = 4096;
            const std::size_t length = std::min(chunk, stream.size() - position);
            framer.feed(stream.data() + position, length, position,
                        [&](const uint8_t* data, uint64_t offset) {
                            emitted.push_back({offset, std::vector<uint8_t>(data, data + kRecordSize)});
                        });
            position += length;
        }
        CHECK(emitted.size() == kRecordCount);
        CHECK(framer.pendingLength() == tail_len);
        CHECK(framer.pendingStart() == kRecordCount * kRecordSize);
        for (std::size_t i = 0; i < emitted.size(); ++i) {
            CHECK(emitted[i].offset == i * kRecordSize);
            CHECK(std::memcmp(emitted[i].bytes.data(),
                              stream.data() + i * kRecordSize, kRecordSize) == 0);
        }
    }
}

std::string writeTempFile(const std::filesystem::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot write " + path.string());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
    return path.string();
}

void testLedgerParsing() {
    const auto dir = std::filesystem::temp_directory_path() / "calbatch_test_ledger";
    std::filesystem::create_directories(dir);
    const std::string zh_path = (dir / "ledger_zh.tsv").string();
    {
        std::ofstream out(zh_path, std::ios::trunc);
        out << "# 实验室逐站批次登记清单\n";
        out << "站号\t批次号\t登记条数\t超限条数\t下限\t上限\n";
        out << "1001\t2001\t5\t0\t0\t100\n";
        out.close();
    }

    const auto zh_ledger = calbatch::loadLedger(zh_path);
    CHECK(zh_ledger.rows.size() == 1);
    const calbatch::LedgerKey key1{1001, 2001};
    const auto it1 = zh_ledger.rows.find(key1);
    CHECK(it1 != zh_ledger.rows.end());
    CHECK(it1->second.expected_records == 5);
    CHECK(it1->second.expected_over_limit == 0);
    CHECK(it1->second.has_limits);
    CHECK(it1->second.lower_limit == 0.0);
    CHECK(it1->second.upper_limit == 100.0);
    CHECK(zh_ledger.stationCount() == 1);

    const std::string csv_path = (dir / "ledger_csv.csv").string();
    writeTempFile(csv_path,
                  "station_id,batch_id,expected_records,expected_over_limit,"
                  "lower_limit,upper_limit\n"
                  "1002,3001,3,1,-10,200\n");
    const auto csv_ledger = calbatch::loadLedger(csv_path);
    CHECK(csv_ledger.rows.size() == 1);
    const calbatch::LedgerKey key2{1002, 3001};
    const auto it2 = csv_ledger.rows.find(key2);
    CHECK(it2 != csv_ledger.rows.end());
    CHECK(it2->second.expected_records == 3);
    CHECK(it2->second.expected_over_limit == 1);
    CHECK(it2->second.lower_limit == -10.0);
    CHECK(it2->second.upper_limit == 200.0);
    CHECK(csv_ledger.stationCount() == 1);

    std::filesystem::remove_all(dir);
}

void testEngineInterleavingCrossFileAndTail() {
    const auto root = std::filesystem::temp_directory_path() / "calbatch_test_engine";
    std::filesystem::remove_all(root);
    const auto data_dir = root / "data";
    const auto out_dir = root / "out";
    std::filesystem::create_directories(data_dir);

    std::vector<uint8_t> file_a;
    auto append_record = [&](uint32_t station, uint32_t batch, uint32_t seq, double base) {
        const auto record = encodeRecord(station, batch, seq, makeMeasurements(base));
        file_a.insert(file_a.end(), record.begin(), record.end());
    };

    append_record(1001, 2001, 1, 10.0);
    append_record(1002, 3001, 1, 20.0);
    append_record(1001, 2001, 2, 11.0);
    append_record(1002, 3001, 2, 21.0);
    append_record(1001, 2001, 3, 12.0);
    const auto zero_record = encodeRecord(1001, 2001, 4, std::array<double, 5>{});
    file_a.insert(file_a.end(), zero_record.begin(), zero_record.end());
    const auto tail_record = encodeRecord(1001, 2001, 5, makeMeasurements(99.0));
    file_a.insert(file_a.end(), tail_record.begin(), tail_record.begin() + 20);
    writeTempFile(data_dir / "batch_a.bin",
                  std::string(reinterpret_cast<const char*>(file_a.data()), file_a.size()));

    std::vector<uint8_t> file_b;
    auto append_b = [&](uint32_t station, uint32_t batch, uint32_t seq, double base) {
        const auto record = encodeRecord(station, batch, seq, makeMeasurements(base));
        file_b.insert(file_b.end(), record.begin(), record.end());
    };
    append_b(1001, 2001, 6, 13.0);
    append_b(1002, 3001, 3, 22.0);
    append_b(1001, 2001, 7, 14.0);
    writeTempFile(data_dir / "batch_b.bin",
                  std::string(reinterpret_cast<const char*>(file_b.data()), file_b.size()));

    const std::string ledger_path = (root / "ledger.tsv").string();
    writeTempFile(ledger_path,
                  "station_id\tbatch_id\texpected_records\texpected_over_limit\t"
                  "lower_limit\tupper_limit\n"
                  "1001\t2001\t5\t0\t0\t100\n"
                  "1002\t3001\t3\t0\t0\t100\n");

    calbatch::ArchiveOptions options;
    options.inputs = {(data_dir / "batch_a.bin").string(),
                      (data_dir / "batch_b.bin").string()};
    options.manifest_path = ledger_path;
    options.output_dir = out_dir.string();
    options.chunk_size = 7;

    calbatch::ArchiveEngine engine;
    const calbatch::ArchiveResult result = engine.run(options);

    CHECK(result.total_input_bytes == file_a.size() + file_b.size());
    CHECK(result.complete_blocks == 9);
    CHECK(result.accepted_records == 8);
    CHECK(result.zero_sectors == 1);
    CHECK(result.tail_fragments == 1);
    CHECK(result.malformed_records == 0);
    CHECK(result.identity_difference == 0);
    CHECK(result.duplicate_batch_conclusions == 0);
    CHECK(result.batch_conclusion_count == 2);
    CHECK(result.cross_file_batch_count == 2);
    CHECK(result.matched_stations == 2);
    CHECK(result.anomalous_station_count == 0);

    const calbatch::BatchReport* batch_2001 = nullptr;
    const calbatch::BatchReport* batch_3001 = nullptr;
    for (const auto& batch : result.batches) {
        if (batch.key.station_id == 1001 && batch.key.batch_id == 2001) batch_2001 = &batch;
        if (batch.key.station_id == 1002 && batch.key.batch_id == 3001) batch_3001 = &batch;
    }
    CHECK(batch_2001 != nullptr);
    CHECK(batch_3001 != nullptr);
    if (batch_2001) {
        CHECK(batch_2001->accepted_records == 5);
        CHECK(batch_2001->zero_sectors == 1);
        CHECK(batch_2001->tail_fragments == 1);
        CHECK(batch_2001->cross_file);
        CHECK(batch_2001->source_file_count == 2);
        CHECK(batch_2001->record_match);
        CHECK(batch_2001->over_limit_match);
        CHECK(batch_2001->action_code == "ARCHIVE_OK");
    }
    if (batch_3001) {
        CHECK(batch_3001->accepted_records == 3);
        CHECK(batch_3001->cross_file);
        CHECK(batch_3001->record_match);
    }

    for (const char* name : {"summary.json", "archive_report.txt", "station_summary.tsv",
                             "batch_summary.tsv", "differences.tsv", "classifications.tsv",
                             "classifications.jsonl"}) {
        CHECK(std::filesystem::exists(out_dir / name));
    }

    std::ifstream classifications(out_dir / "classifications.tsv");
    std::string content((std::istreambuf_iterator<char>(classifications)),
                        std::istreambuf_iterator<char>());
    CHECK(content.find("ZERO_MEASUREMENT_SECTOR") != std::string::npos);
    CHECK(content.find("TRUNCATED_TAIL_RECORD") != std::string::npos);
    CHECK(content.find("false") != std::string::npos);
    CHECK(content.find(std::to_string(file_a.size() - 20)) != std::string::npos);

    std::filesystem::remove_all(root);
}

void testOverLimitMismatchAndDifference() {
    const auto root = std::filesystem::temp_directory_path() / "calbatch_test_overlimit";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "data");

    std::vector<uint8_t> bytes;
    const auto good = encodeRecord(7001, 9001, 1, makeMeasurements(10.0));
    bytes.insert(bytes.end(), good.begin(), good.end());
    std::array<double, 5> hot = {10.0, 20.0, 150.0, 30.0, 40.0};
    const auto bad = encodeRecord(7001, 9001, 2, hot);
    bytes.insert(bytes.end(), bad.begin(), bad.end());
    writeTempFile(root / "data" / "o.bin",
                  std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    writeTempFile(root / "ledger.tsv",
                  "station_id\tbatch_id\texpected_records\texpected_over_limit\t"
                  "lower_limit\tupper_limit\n"
                  "7001\t9001\t2\t0\t0\t100\n");

    calbatch::ArchiveOptions options;
    options.inputs = {(root / "data" / "o.bin").string()};
    options.manifest_path = (root / "ledger.tsv").string();
    options.output_dir = (root / "out").string();

    calbatch::ArchiveEngine engine;
    const calbatch::ArchiveResult result = engine.run(options);
    CHECK(result.accepted_records == 2);
    CHECK(result.anomalous_station_count == 1);
    CHECK(result.differences.size() == 1);
    if (!result.differences.empty()) {
        CHECK(result.differences[0].observed_over_limit == 1);
        CHECK(result.differences[0].over_limit_delta == 1);
        CHECK(result.differences[0].action_code == "RECHECK_LIMITS_AND_RESEND_BATCH");
    }
    const auto& station = result.stations.front();
    CHECK(station.action_code == "RECONCILE_REGISTRATION");
    std::filesystem::remove_all(root);
}

} // namespace

int main() {
    testEncodeDecodeRoundTrip();
    testFramerFixedChunkSizes();
    testFramerRandomSplits();
    testLedgerParsing();
    testEngineInterleavingCrossFileAndTail();
    testOverLimitMismatchAndDifference();

    std::cout << "calbatch tests: " << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
