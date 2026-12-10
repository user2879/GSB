#ifndef REED_BATCH_HPP
#define REED_BATCH_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace reed {

enum class OutputFormat {
    Jsonl,
    Tsv,
};

enum class SequenceStatus {
    Ok,
    EmptySequence,
    ParseError,
};

const char* sequence_status_name(SequenceStatus status);

struct BatchOptions {
    std::string input_path;
    std::string output_path;
    // Empty means no JSON summary file is written by the library; the CLI
    // chooses a companion path when the user does not pass --summary.
    std::string summary_path;
    OutputFormat output_format = OutputFormat::Jsonl;
    // When true, every sequence line is "<id> <count> <count integers>".
    // When false (default) every token after the id is an element.
    bool count_prefix = false;
    // Number of worker threads for per-sequence parse/kernel/format work.
    // 1 (library default) is the deterministic serial path; the CLI passes an
    // auto-sized value when the user does not request --threads.
    int threads = 1;
};

struct DescriptionInfo {
    bool sample_rate_present = false;
    bool target_frequency_present = false;
    double sample_rate = 0.0;
    double target_frequency = 0.0;
    std::vector<std::string> issues;

    bool valid() const { return issues.empty(); }
};

struct BatchReport {
    bool ok = true;
    std::string error;

    std::string input_path;
    std::string output_path;
    std::string summary_path;

    // Number of sequence records found in the batch (one result line each).
    std::uint64_t sequence_count = 0;
    // Number of result records actually written (equals sequence_count).
    std::uint64_t result_entry_count = 0;
    std::uint64_t empty_sequence_count = 0;
    std::uint64_t parse_error_count = 0;
    std::uint64_t ok_sequence_count = 0;

    // Sum of element lengths over every sequence record; empty records add 0.
    std::uint64_t processed_elements = 0;

    DescriptionInfo description;
    bool empty_batch = false;
    // Number of batch-level anomaly conditions: description problem +
    // empty batch.  Empty *sequences* are counted separately.
    std::uint64_t batch_anomaly_count = 0;

    double elapsed_seconds = 0.0;
    double throughput_elements_per_second = 0.0;

    std::uint64_t peak_rss_bytes = 0;
    std::uint64_t current_rss_bytes = 0;

    // Core-kernel timing buckets used by the long/short ratio requirement.
    std::uint64_t long_len_ge_8192_count = 0;
    std::uint64_t long_kernel_ns_sum = 0;
    std::uint64_t short_len_eq_64_count = 0;
    std::uint64_t short_kernel_ns_sum = 0;
    // Whole per-record worker cost (parse + canonical kernel + formatting),
    // bucketed with the same length predicates as the kernel-only timers.
    std::uint64_t long_process_ns_sum = 0;
    std::uint64_t short_process_ns_sum = 0;

    double long_avg_kernel_ns() const;
    double short_avg_kernel_ns() const;
    double long_short_ratio() const;
    double long_avg_process_ns() const;
    double short_avg_process_ns() const;
    double long_short_process_ratio() const;

    std::string batch_state() const;
    std::string to_json() const;
    std::string to_human_summary() const;
};

// Runs one batch end to end: read input, compute every canonical offset,
// write the result file and (when summary_path is set) the JSON summary.
// Business anomalies never make the function return false: missing/invalid
// description, empty sequences and an empty batch are reported in the
// BatchReport and emitted as explicit status markers.  Only I/O or usage
// failures set ok=false.
BatchReport run_batch(const BatchOptions& options);

// Parses a batch descriptor token stream.  Exposed for unit tests.
void parse_descriptor_tokens(const std::string& line, DescriptionInfo& info);

// Validates a parsed description against the business-explainable ranges.
// Exposed for unit tests.
void validate_description(DescriptionInfo& info);

// Peak resident set size of the current process in bytes (VmHWM, fallback
// getrusage ru_maxrss).
std::uint64_t peak_rss_bytes();
std::uint64_t current_rss_bytes();

}  // namespace reed

#endif  // REED_BATCH_HPP
