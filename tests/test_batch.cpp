#include "reed/batch.hpp"
#include "reed/canonical.hpp"

#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct ResultRow {
    std::optional<std::size_t> offset;
    std::string status;
    std::uint64_t length = 0;
};

std::string temp_path(const std::string& name) {
    return std::string(::testing::TempDir()) + "reed_test_" + name + ".batch";
}

void write_file(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good()) << "cannot write " << path;
    out << content;
    out.close();
    ASSERT_TRUE(out.good());
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

std::map<std::string, ResultRow> parse_jsonl_results(const std::string& path) {
    std::map<std::string, ResultRow> rows;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }
        const std::string id_key = "\"id\":\"";
        const std::size_t id_pos = line.find(id_key);
        if (id_pos == std::string::npos) {
            continue;
        }
        const std::size_t id_start = id_pos + id_key.size();
        const std::size_t id_end = line.find('"', id_start);
        const std::string id = line.substr(id_start, id_end - id_start);

        ResultRow row;
        const std::string offset_key = "\"offset\":";
        const std::size_t off_pos = line.find(offset_key);
        if (off_pos == std::string::npos) {
            continue;
        }
        const std::size_t off_start = off_pos + offset_key.size();
        if (line.compare(off_start, 4, "null") == 0) {
            row.offset = std::nullopt;
        } else {
            row.offset = static_cast<std::size_t>(
                std::stoull(line.substr(off_start, line.find(',', off_start) -
                                              off_start)));
        }

        const std::string len_key = "\"length\":";
        const std::size_t len_pos = line.find(len_key);
        row.length = std::stoull(line.substr(
            len_pos + len_key.size(),
            line.find(',', len_pos + len_key.size()) - (len_pos + len_key.size())));

        const std::string status_key = "\"status\":\"";
        const std::size_t status_pos = line.find(status_key);
        const std::size_t status_start = status_pos + status_key.size();
        row.status =
            line.substr(status_start, line.find('"', status_start) - status_start);

        rows[id] = row;
    }
    return rows;
}

std::size_t brute_offset(const std::vector<int>& values) {
    const std::size_t n = values.size();
    std::size_t best = 0;
    auto rot = [&](std::size_t start) {
        std::vector<int> r;
        for (std::size_t k = 0; k < n; ++k) {
            r.push_back(values[(start + k) % n]);
        }
        return r;
    };
    auto best_rot = rot(0);
    for (std::size_t k = 1; k < n; ++k) {
        auto candidate = rot(k);
        if (candidate < best_rot) {
            best_rot = candidate;
            best = k;
        }
    }
    return best;
}

reed::BatchOptions make_options(const std::string& input,
                                const std::string& output,
                                const std::string& summary) {
    reed::BatchOptions options;
    options.input_path = input;
    options.output_path = output;
    options.summary_path = summary;
    return options;
}

}  // namespace

TEST(DescriptionValidation, AcceptsNormalDescription) {
    reed::DescriptionInfo info;
    reed::parse_descriptor_tokens(
        "batch sample_rate=48000 target_frequency=440.0", info);
    reed::validate_description(info);
    EXPECT_TRUE(info.valid());
    EXPECT_TRUE(info.sample_rate_present);
    EXPECT_TRUE(info.target_frequency_present);
    EXPECT_DOUBLE_EQ(info.sample_rate, 48000.0);
    EXPECT_DOUBLE_EQ(info.target_frequency, 440.0);
}

TEST(DescriptionValidation, FlagsMissingAndUnreasonableValues) {
    struct Case {
        std::string text;
        std::vector<std::string> expected_issues;
    };
    const Case cases[] = {
        {"", {"SAMPLE_RATE_MISSING", "TARGET_FREQUENCY_MISSING"}},
        {"sample_rate=0 target_frequency=440", {"SAMPLE_RATE_OUT_OF_RANGE"}},
        {"sample_rate=-48000 target_frequency=440",
         {"SAMPLE_RATE_OUT_OF_RANGE"}},
        {"sample_rate=notanumber target_frequency=440",
         {"SAMPLE_RATE_MISSING"}},
        {"sample_rate=48000 target_frequency=0",
         {"TARGET_FREQUENCY_OUT_OF_RANGE"}},
        {"sample_rate=48000 target_frequency=-1",
         {"TARGET_FREQUENCY_OUT_OF_RANGE"}},
        {"sample_rate=48000 target_frequency=1e9",
         {"TARGET_FREQUENCY_OUT_OF_RANGE"}},
        {"sr=96000 freq=261.63", {}},
    };
    for (const Case& test_case : cases) {
        reed::DescriptionInfo info;
        reed::parse_descriptor_tokens(test_case.text, info);
        reed::validate_description(info);
        EXPECT_EQ(info.issues, test_case.expected_issues)
            << "for text: " << test_case.text;
    }
}

TEST(BatchEndToEnd, MixedCategoriesAllCorrect) {
    const std::string input = temp_path("mixed_in");
    const std::string output = temp_path("mixed_out.jsonl");
    const std::string summary = temp_path("mixed_summary.json");
    write_file(input,
               "# batch sample_rate=48000 target_frequency=440\n"
               "single-1 7\n"
               "all-eq 3 3 3 3 3\n"
               "periodic-ab 0 1 0 1 0 1 0 1\n"
               "periodic-rot 1 0 1 0 1 0 1 0\n"
               "near-1 0 1 2 3 0 1 2 3 0 1 2 9\n"
               "negatives -1 -5 -1 -5 -1 -5\n");

    reed::BatchReport report =
        reed::run_batch(make_options(input, output, summary));
    ASSERT_TRUE(report.ok) << report.error;
    EXPECT_EQ(report.batch_state(), "OK");
    EXPECT_EQ(report.sequence_count, 6u);
    EXPECT_EQ(report.result_entry_count, 6u);
    EXPECT_EQ(report.ok_sequence_count, 6u);
    EXPECT_EQ(report.empty_sequence_count, 0u);
    EXPECT_EQ(report.parse_error_count, 0u);
    EXPECT_EQ(report.processed_elements,
              1u + 5u + 8u + 8u + 12u + 6u);
    EXPECT_EQ(report.batch_anomaly_count, 0u);
    EXPECT_GT(report.elapsed_seconds, 0.0);
    EXPECT_GT(report.peak_rss_bytes, 0u);

    const auto rows = parse_jsonl_results(output);
    ASSERT_EQ(rows.size(), 6u);
    EXPECT_EQ(rows.at("single-1").offset.value(), 0u);
    EXPECT_EQ(rows.at("all-eq").offset.value(), 0u);
    EXPECT_EQ(rows.at("periodic-ab").offset.value(), 0u);
    EXPECT_EQ(rows.at("periodic-rot").offset.value(), 1u);
    EXPECT_EQ(rows.at("near-1").offset.value(),
              brute_offset({0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 9}));
    // Rotated [-5,-1] motif: the smallest element -5 first appears at index 1.
    EXPECT_EQ(rows.at("negatives").offset.value(), 1u);

    const std::string summary_text = read_file(summary);
    EXPECT_NE(summary_text.find("\"batch_state\": \"OK\""),
              std::string::npos);
    EXPECT_NE(summary_text.find("\"processed_elements\": 40"),
              std::string::npos);
}

TEST(BatchEndToEnd, InvalidDescriptionStillProcessesSequences) {
    const std::string input = temp_path("bad_desc_in");
    const std::string output = temp_path("bad_desc_out.jsonl");
    const std::string summary = temp_path("bad_desc_summary.json");
    write_file(input,
               "# batch sample_rate=0 target_frequency=not-a-number\n"
               "seq-a 4 4 1 4\n"
               "seq-b 2 3 1 2 3 1\n");

    reed::BatchReport report =
        reed::run_batch(make_options(input, output, summary));
    ASSERT_TRUE(report.ok) << report.error;
    EXPECT_EQ(report.batch_state(), "DESCRIPTION_INVALID");
    EXPECT_EQ(report.batch_anomaly_count, 1u);
    EXPECT_FALSE(report.description.valid());
    EXPECT_EQ(report.sequence_count, 2u);
    EXPECT_EQ(report.ok_sequence_count, 2u);

    const auto rows = parse_jsonl_results(output);
    EXPECT_EQ(rows.at("seq-a").offset.value(),
              brute_offset({4, 4, 1, 4}));
    EXPECT_EQ(rows.at("seq-b").offset.value(), 2u);  // [2,3,1] -> phase of 1
}

TEST(BatchEndToEnd, MissingDescriptionMarksBatch) {
    const std::string input = temp_path("no_desc_in");
    const std::string output = temp_path("no_desc_out.jsonl");
    const std::string summary = temp_path("no_desc_summary.json");
    write_file(input, "only-seq 9 8 7\n");

    reed::BatchReport report =
        reed::run_batch(make_options(input, output, summary));
    ASSERT_TRUE(report.ok) << report.error;
    EXPECT_EQ(report.batch_state(), "DESCRIPTION_INVALID");
    EXPECT_EQ(report.batch_anomaly_count, 1u);
    EXPECT_EQ(report.description.issues.size(), 2u);
    const auto rows = parse_jsonl_results(output);
    EXPECT_EQ(rows.at("only-seq").offset.value(), 2u);
}

TEST(BatchEndToEnd, EmptySequenceEntriesGetMarkers) {
    const std::string input = temp_path("empty_seq_in");
    const std::string output = temp_path("empty_seq_out.jsonl");
    const std::string summary = temp_path("empty_seq_summary.json");
    write_file(input,
               "# batch sample_rate=44100 target_frequency=330\n"
               "before 1 0 1\n"
               "empty-one\n"
               "empty-two   \n"
               "after 2 2 1 2 2\n");

    reed::BatchReport report =
        reed::run_batch(make_options(input, output, summary));
    ASSERT_TRUE(report.ok) << report.error;
    EXPECT_EQ(report.sequence_count, 4u);
    EXPECT_EQ(report.empty_sequence_count, 2u);
    EXPECT_EQ(report.ok_sequence_count, 2u);
    EXPECT_EQ(report.processed_elements, 3u + 5u);

    const auto rows = parse_jsonl_results(output);
    ASSERT_TRUE(rows.at("empty-one").offset == std::nullopt);
    EXPECT_EQ(rows.at("empty-one").status, "EMPTY_SEQUENCE");
    EXPECT_EQ(rows.at("empty-two").status, "EMPTY_SEQUENCE");
    EXPECT_EQ(rows.at("before").offset.value(), 1u);
    EXPECT_EQ(rows.at("after").offset.value(), 2u);
}

TEST(BatchEndToEnd, EmptyBatchIsNotFailure) {
    const std::string input = temp_path("empty_batch_in");
    const std::string output = temp_path("empty_batch_out.jsonl");
    const std::string summary = temp_path("empty_batch_summary.json");
    write_file(input,
               "# just a comment\n"
               "\n"
               "   \n");

    reed::BatchReport report =
        reed::run_batch(make_options(input, output, summary));
    ASSERT_TRUE(report.ok) << report.error;
    EXPECT_TRUE(report.empty_batch);
    EXPECT_EQ(report.sequence_count, 0u);
    EXPECT_EQ(report.result_entry_count, 0u);
    EXPECT_EQ(report.processed_elements, 0u);
    EXPECT_EQ(report.batch_state(), "DESCRIPTION_INVALID_AND_EMPTY_BATCH");
    EXPECT_EQ(report.batch_anomaly_count, 2u);
    EXPECT_EQ(read_file(output), "");
    const std::string summary_text = read_file(summary);
    EXPECT_NE(summary_text.find("\"empty_batch\": true"), std::string::npos);
}

TEST(BatchEndToEnd, EmptyBatchWithValidDescription) {
    const std::string input = temp_path("empty_batch_ok_in");
    const std::string output = temp_path("empty_batch_ok_out.jsonl");
    const std::string summary = temp_path("empty_batch_ok_summary.json");
    write_file(input, "# batch sample_rate=48000 target_frequency=440\n");

    reed::BatchReport report =
        reed::run_batch(make_options(input, output, summary));
    ASSERT_TRUE(report.ok) << report.error;
    EXPECT_EQ(report.batch_state(), "EMPTY_BATCH");
    EXPECT_EQ(report.batch_anomaly_count, 1u);
    EXPECT_TRUE(report.description.valid());
}

TEST(BatchEndToEnd, CountPrefixMode) {
    const std::string input = temp_path("count_prefix_in");
    const std::string output = temp_path("count_prefix_out.jsonl");
    const std::string summary = temp_path("count_prefix_summary.json");
    write_file(input, "cp-a 4 0 1 0 1\n"
                      "cp-b 3 9 9 2\n"
                      "cp-bad 3 1 2\n");

    reed::BatchOptions options =
        make_options(input, output, summary);
    options.count_prefix = true;
    reed::BatchReport report = reed::run_batch(options);
    ASSERT_TRUE(report.ok) << report.error;
    EXPECT_EQ(report.sequence_count, 3u);
    EXPECT_EQ(report.parse_error_count, 1u);
    const auto rows = parse_jsonl_results(output);
    EXPECT_EQ(rows.at("cp-a").offset.value(), 0u);
    EXPECT_EQ(rows.at("cp-b").offset.value(), 2u);
    EXPECT_EQ(rows.at("cp-bad").status, "PARSE_ERROR");
    EXPECT_FALSE(rows.at("cp-bad").offset.has_value());
}

TEST(BatchEndToEnd, TsvFormatAndReorderStability) {
    const std::string input_a = temp_path("tsv_a_in");
    const std::string output_a = temp_path("tsv_a_out.tsv");
    const std::string summary_a = temp_path("tsv_a_summary.json");
    write_file(input_a,
               "# batch sample_rate=48000 target_frequency=440\n"
               "alpha 0 1 2 0 1 2\n"
               "beta 5 5 5\n"
               "gamma 9 1 9 1 9 1\n");
    reed::BatchOptions opts_a =
        make_options(input_a, output_a, summary_a);
    opts_a.output_format = reed::OutputFormat::Tsv;
    reed::BatchReport report_a = reed::run_batch(opts_a);
    ASSERT_TRUE(report_a.ok) << report_a.error;
    const std::string tsv = read_file(output_a);
    EXPECT_NE(tsv.find("alpha\t0\t6\tOK\n"), std::string::npos);
    EXPECT_NE(tsv.find("beta\t0\t3\tOK\n"), std::string::npos);
    EXPECT_NE(tsv.find("gamma\t1\t6\tOK\n"), std::string::npos);

    // Same sequences in a different order must yield identical per-id offsets.
    const std::string input_b = temp_path("tsv_b_in");
    const std::string output_b = temp_path("tsv_b_out.jsonl");
    const std::string summary_b = temp_path("tsv_b_summary.json");
    write_file(input_b,
               "# batch sample_rate=48000 target_frequency=440\n"
               "beta 5 5 5\n"
               "gamma 9 1 9 1 9 1\n"
               "alpha 0 1 2 0 1 2\n");
    reed::BatchReport report_b =
        reed::run_batch(make_options(input_b, output_b, summary_b));
    ASSERT_TRUE(report_b.ok) << report_b.error;
    const auto rows_b = parse_jsonl_results(output_b);
    EXPECT_EQ(rows_b.at("alpha").offset.value(), 0u);
    EXPECT_EQ(rows_b.at("beta").offset.value(), 0u);
    EXPECT_EQ(rows_b.at("gamma").offset.value(), 1u);
    EXPECT_EQ(report_a.processed_elements, report_b.processed_elements);
}

TEST(BatchEndToEnd, MissingInputReturnsFailure) {
    reed::BatchReport report = reed::run_batch(make_options(
        temp_path("does_not_exist_input"), temp_path("missing_out.jsonl"),
        temp_path("missing_summary.json")));
    EXPECT_FALSE(report.ok);
    EXPECT_NE(report.error.find("cannot open input"), std::string::npos);
}

TEST(BatchParallel, ThreadedPipelineMatchesSerialAndPreservesOrder) {
    const std::string input = temp_path("par_in");
    const std::string out_serial = temp_path("par_serial.jsonl");
    const std::string out_t4 = temp_path("par_t4.jsonl");
    const std::string out_t8 = temp_path("par_t8.jsonl");
    const std::string sum_serial = temp_path("par_serial_summary.json");
    const std::string sum_t4 = temp_path("par_t4_summary.json");
    const std::string sum_t8 = temp_path("par_t8_summary.json");

    struct Spec {
        std::string id;
        std::vector<int> values;
    };
    std::vector<Spec> specs;
    std::string content = "# batch sample_rate=48000 target_frequency=440\n";
    unsigned seed = 20261211u;
    auto next_random = [&]() -> int {
        seed = seed * 1103515245u + 12345u;
        return static_cast<int>((seed >> 16) % 7u) - 3;
    };

    constexpr int kSpecCount = 240;
    for (int s = 0; s < kSpecCount; ++s) {
        std::vector<int> values;
        std::size_t length = 0;
        const int bucket = s % 7;
        if (bucket == 0) {
            length = 1;
        } else if (bucket == 1) {
            length = 64;
        } else if (bucket == 2) {
            length = static_cast<std::size_t>(300 + (s % 50) * 17);
        } else if (bucket == 3) {
            length = 8192;
        } else if (bucket == 4) {
            length = static_cast<std::size_t>(2 + (s % 9));
        } else {
            length = static_cast<std::size_t>(100 + (s % 300));
        }
        const int motif_length = 2 + (s % 5);
        for (std::size_t k = 0; k < length; ++k) {
            if (s % 3 == 0) {
                values.push_back(static_cast<int>(k % motif_length) - 1);
            } else {
                values.push_back(next_random());
            }
        }
        Spec spec;
        spec.id = "p" + std::to_string(s);
        spec.values = std::move(values);
        content += spec.id;
        for (int value : spec.values) {
            content.push_back(' ');
            content += std::to_string(value);
        }
        content.push_back('\n');
        specs.push_back(std::move(spec));
    }
    content += "p-empty\n";
    content += "p-alleq";
    for (int k = 0; k < 50; ++k) {
        content += " 7";
    }
    content.push_back('\n');

    write_file(input, content);

    reed::BatchOptions serial_options =
        make_options(input, out_serial, sum_serial);
    serial_options.threads = 1;
    const reed::BatchReport serial_report =
        reed::run_batch(serial_options);
    ASSERT_TRUE(serial_report.ok) << serial_report.error;

    reed::BatchOptions t4_options = make_options(input, out_t4, sum_t4);
    t4_options.threads = 4;
    const reed::BatchReport t4_report = reed::run_batch(t4_options);
    ASSERT_TRUE(t4_report.ok) << t4_report.error;

    reed::BatchOptions t8_options = make_options(input, out_t8, sum_t8);
    t8_options.threads = 8;
    const reed::BatchReport t8_report = reed::run_batch(t8_options);
    ASSERT_TRUE(t8_report.ok) << t8_report.error;

    const std::string serial_text = read_file(out_serial);
    const std::string t4_text = read_file(out_t4);
    const std::string t8_text = read_file(out_t8);
    EXPECT_EQ(t4_text, serial_text);
    EXPECT_EQ(t8_text, serial_text);

    EXPECT_EQ(t4_report.sequence_count, serial_report.sequence_count);
    EXPECT_EQ(t4_report.processed_elements,
              serial_report.processed_elements);
    EXPECT_EQ(t4_report.ok_sequence_count, serial_report.ok_sequence_count);
    EXPECT_EQ(t4_report.empty_sequence_count,
              serial_report.empty_sequence_count);
    EXPECT_EQ(t4_report.sequence_count,
              static_cast<std::uint64_t>(kSpecCount + 2));
    EXPECT_EQ(t4_report.empty_sequence_count, 1u);

    std::uint64_t expected_elements = 0;
    for (const Spec& spec : specs) {
        expected_elements += spec.values.size();
    }
    expected_elements += 50;  // p-alleq
    EXPECT_EQ(t4_report.processed_elements, expected_elements);

    // Raw output lines must follow input id order exactly, including the
    // trailing empty sequence marker.
    std::vector<std::string> output_ids;
    std::ifstream result_in(out_t4, std::ios::binary);
    std::string line;
    while (std::getline(result_in, line)) {
        const std::string marker = "\"id\":\"";
        const std::size_t pos = line.find(marker);
        ASSERT_NE(pos, std::string::npos);
        const std::size_t start = pos + marker.size();
        output_ids.push_back(line.substr(start, line.find('"', start) - start));
    }
    ASSERT_EQ(output_ids.size(), specs.size() + 2u);
    for (std::size_t i = 0; i < specs.size(); ++i) {
        EXPECT_EQ(output_ids[i], specs[i].id);
    }
    EXPECT_EQ(output_ids[specs.size()], "p-empty");
    EXPECT_EQ(output_ids[specs.size() + 1], "p-alleq");

    // Independent brute-force checks for every short sequence in the batch.
    const auto rows = parse_jsonl_results(out_t4);
    for (const Spec& spec : specs) {
        if (spec.values.size() <= 128) {
            ASSERT_TRUE(rows.at(spec.id).offset.has_value()) << spec.id;
            EXPECT_EQ(rows.at(spec.id).offset.value(),
                      brute_offset(spec.values))
                << "id=" << spec.id << " n=" << spec.values.size();
        }
    }
    EXPECT_EQ(rows.at("p-empty").status, "EMPTY_SEQUENCE");
    EXPECT_FALSE(rows.at("p-empty").offset.has_value());
    EXPECT_EQ(rows.at("p-alleq").offset.value(), 0u);
}
