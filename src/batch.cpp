#include "reed/batch.hpp"

#include "reed/canonical.hpp"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <array>
#include <climits>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <errno.h>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace reed {

namespace {

constexpr double kSampleRateMin = 1.0;
constexpr double kSampleRateMax = 10'000'000.0;
constexpr double kTargetFrequencyMin = 1.0;
constexpr double kTargetFrequencyMax = 100'000.0;

constexpr std::size_t kIoBufferSize = 1 << 20;
constexpr std::size_t kOutputFlushBytes = 1 << 20;

bool is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\v' || c == '\f';
}

std::string lower_ascii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        out[i] = c;
    }
    return out;
}

bool parse_double_token(std::string_view token, double& value) {
    std::string copy(token);
    if (copy.empty()) {
        return false;
    }
    char* end = nullptr;
    errno = 0;
    const double parsed = std::strtod(copy.c_str(), &end);
    if (end == copy.c_str() || (end != nullptr && *end != '\0')) {
        return false;
    }
    if (!std::isfinite(parsed)) {
        return false;
    }
    value = parsed;
    return true;
}

std::vector<std::string_view> split_tokens(std::string_view line,
                                          std::vector<std::string_view>& tokens) {
    tokens.clear();
    std::size_t pos = 0;
    while (pos < line.size()) {
        while (pos < line.size() && is_ws(line[pos])) {
            ++pos;
        }
        if (pos >= line.size()) {
            break;
        }
        const std::size_t start = pos;
        while (pos < line.size() && !is_ws(line[pos])) {
            ++pos;
        }
        tokens.push_back(line.substr(start, pos - start));
    }
    return tokens;
}

bool starts_with_word(std::string_view line, std::size_t pos,
                      const char* word) {
    std::size_t length = 0;
    while (word[length] != '\0') {
        ++length;
    }
    if (pos + length > line.size()) {
        return false;
    }
    for (std::size_t i = 0; i < length; ++i) {
        char actual = line[pos + i];
        if (actual >= 'A' && actual <= 'Z') {
            actual = static_cast<char>(actual - 'A' + 'a');
        }
        if (actual != word[i]) {
            return false;
        }
    }
    return pos + length == line.size() || is_ws(line[pos + length]);
}

// Tight single-pass parser for a sequence record line.  The first token is
// the position id; every following whitespace-delimited token is an integer
// element.  With count_prefix the second token is "<count>" and exactly
// count element tokens must follow.  This hot path avoids building a vector
// of string views and rescanning tokens.
//
// Returns false only for a malformed numeric token.  A line containing just
// the id yields an empty values vector (empty sequence).
bool parse_sequence_direct(std::string_view line, bool count_prefix,
                            std::string& id_out,
                            std::vector<std::int64_t>& values,
                            bool& count_mismatch) {
    count_mismatch = false;
    values.clear();

    std::size_t pos = 0;
    const std::size_t size = line.size();
    while (pos < size && is_ws(line[pos])) {
        ++pos;
    }
    const std::size_t id_begin = pos;
    while (pos < size && !is_ws(line[pos])) {
        ++pos;
    }
    std::string_view id_token = line.substr(id_begin, pos - id_begin);
    if (id_token.size() >= 2 &&
        ((id_token.front() == '"' && id_token.back() == '"') ||
         (id_token.front() == '\'' && id_token.back() == '\''))) {
        id_out.assign(id_token.substr(1, id_token.size() - 2));
    } else {
        id_out.assign(id_token);
    }

    auto parse_one_integer = [&](std::int64_t& value) -> bool {
        while (pos < size && is_ws(line[pos])) {
            ++pos;
        }
        if (pos >= size) {
            return false;
        }
        bool negative = false;
        if (line[pos] == '-' || line[pos] == '+') {
            negative = line[pos] == '-';
            ++pos;
        }
        std::uint64_t magnitude = 0;
        bool any_digit = false;
        while (pos < size) {
            const char c = line[pos];
            if (c < '0' || c > '9') {
                break;
            }
            magnitude = magnitude * 10 + static_cast<std::uint64_t>(c - '0');
            any_digit = true;
            if (magnitude > static_cast<std::uint64_t>(INT64_MAX) + 1) {
                return false;
            }
            ++pos;
        }
        if (!any_digit) {
            return false;
        }
        if (pos < size && !is_ws(line[pos])) {
            return false;
        }
        if (negative) {
            if (magnitude > static_cast<std::uint64_t>(INT64_MAX) + 1) {
                return false;
            }
            value = -static_cast<std::int64_t>(magnitude);
        } else {
            if (magnitude > static_cast<std::uint64_t>(INT64_MAX)) {
                return false;
            }
            value = static_cast<std::int64_t>(magnitude);
        }
        return true;
    };

    if (count_prefix) {
        std::int64_t declared = 0;
        if (!parse_one_integer(declared) || declared < 0) {
            return false;
        }
        std::int64_t value = 0;
        while (parse_one_integer(value)) {
            values.push_back(value);
        }
        // parse_one_integer returns false at end-of-line or on a bad token;
        // distinguish end-of-line from malformed content by checking the pos.
        if (pos < size) {
            return false;
        }
        if (static_cast<std::int64_t>(values.size()) != declared) {
            count_mismatch = true;
        }
        return true;
    }

    std::int64_t value = 0;
    while (parse_one_integer(value)) {
        values.push_back(value);
    }
    return pos >= size;
}

void append_json_quoted(std::string& out, std::string_view text) {
    out.push_back('"');
    for (char c : text) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buffer[7];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                                  static_cast<unsigned char>(c));
                    out += buffer;
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    out.push_back('"');
}

std::string format_double(double value) {
    std::ostringstream stream;
    stream.precision(15);
    stream << value;
    return stream.str();
}

// Reads text lines from a file descriptor with a bounded reusable buffer.
// A single sequence line may be arbitrarily long; it is accumulated in
// line_ while the fixed I/O buffer stays at ~1 MiB.
class LineReader {
public:
    explicit LineReader(int fd) : fd_(fd) {}

    bool next(std::string_view& line) {
        line_.clear();
        for (;;) {
            if (pos_ < len_) {
                char* segment = buffer_.data() + pos_;
                const void* found =
                    std::memchr(segment, '\n', len_ - pos_);
                if (found != nullptr) {
                    const char* nl = static_cast<const char*>(found);
                    const std::size_t take =
                        static_cast<std::size_t>(nl - segment);
                    pos_ = static_cast<std::size_t>(nl - buffer_.data()) + 1;
                    if (line_.empty()) {
                        // The whole line lives inside the reusable I/O buffer:
                        // return a direct view and avoid one full-line copy.
                        std::size_t content_len = take;
                        if (content_len > 0 && segment[content_len - 1] == '\r') {
                            --content_len;
                        }
                        line = std::string_view(segment, content_len);
                    } else {
                        line_.append(segment, take);
                        if (!line_.empty() && line_.back() == '\r') {
                            line_.pop_back();
                        }
                        line = line_;
                    }
                    return true;
                }
                line_.append(buffer_.data() + pos_, len_ - pos_);
            }
            pos_ = 0;
            len_ = 0;
            ssize_t bytes = ::read(fd_, buffer_.data(), buffer_.size());
            if (bytes < 0) {
                if (errno == EINTR) {
                    continue;
                }
                read_error_ = true;
                return false;
            }
            if (bytes == 0) {
                if (!line_.empty()) {
                    if (line_.back() == '\r') {
                        line_.pop_back();
                    }
                    line = line_;
                    return true;
                }
                return false;
            }
            len_ = static_cast<std::size_t>(bytes);
        }
    }

    bool read_error() const { return read_error_; }

private:
    int fd_;
    std::array<char, kIoBufferSize> buffer_{};
    std::size_t pos_ = 0;
    std::size_t len_ = 0;
    std::string line_;
    bool read_error_ = false;
};

class BufferedWriter {
public:
    explicit BufferedWriter(int fd) : fd_(fd) {}

    void write(std::string_view data) {
        buffer_.append(data.data(), data.size());
        if (buffer_.size() >= kOutputFlushBytes) {
            flush();
        }
    }

    void flush() {
        std::size_t offset = 0;
        while (offset < buffer_.size()) {
            const ssize_t written =
                ::write(fd_, buffer_.data() + offset, buffer_.size() - offset);
            if (written < 0) {
                if (errno == EINTR) {
                    continue;
                }
                write_error_ = true;
                return;
            }
            offset += static_cast<std::size_t>(written);
        }
        buffer_.clear();
    }

    bool write_error() const { return write_error_; }

private:
    int fd_;
    std::string buffer_;
    bool write_error_ = false;
};

std::uint64_t read_proc_status_kb(const char* key) {
    FILE* file = std::fopen("/proc/self/status", "r");
    if (file == nullptr) {
        return 0;
    }
    char line[512];
    std::uint64_t kilobytes = 0;
    const std::size_t key_len = std::strlen(key);
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        if (std::strncmp(line, key, key_len) == 0) {
            std::sscanf(line + key_len, "%llu",
                        reinterpret_cast<unsigned long long*>(&kilobytes));
            break;
        }
    }
    std::fclose(file);
    return kilobytes;
}

bool is_sample_rate_key(const std::string& key) {
    return key == "sample_rate" || key == "samplerate" ||
           key == "sample_rate_hz" || key == "sampling_rate" ||
           key == "sr" || key == "fs";
}

bool is_target_frequency_key(const std::string& key) {
    return key == "target_frequency" || key == "targetfrequency" ||
           key == "target_freq" || key == "target_hz" ||
           key == "frequency" || key == "freq" || key == "pitch";
}

// Extracts key=value assignments from a metadata line.  Tokens may also
// use key:value.  Returns the number of recognized assignments.
std::size_t extract_assignments(std::string_view line, DescriptionInfo& info) {
    std::vector<std::string_view> tokens;
    split_tokens(line, tokens);
    std::size_t assigned = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        std::string_view token = tokens[i];
        std::string key;
        std::string_view value_text;
        bool has_separator = false;
        for (std::size_t p = 0; p < token.size(); ++p) {
            if (token[p] == '=' || token[p] == ':') {
                key = lower_ascii(token.substr(0, p));
                value_text = token.substr(p + 1);
                has_separator = true;
                break;
            }
        }
        if (!has_separator) {
            const std::string lowered = lower_ascii(token);
            if ((is_sample_rate_key(lowered) ||
                 is_target_frequency_key(lowered)) &&
                i + 1 < tokens.size()) {
                key = lowered;
                value_text = tokens[i + 1];
                ++i;
            } else {
                continue;
            }
        } else {
            key = lower_ascii(key);
        }

        double numeric = 0.0;
        if (!parse_double_token(value_text, numeric)) {
            continue;
        }
        if (is_sample_rate_key(key)) {
            info.sample_rate_present = true;
            info.sample_rate = numeric;
            ++assigned;
        } else if (is_target_frequency_key(key)) {
            info.target_frequency_present = true;
            info.target_frequency = numeric;
            ++assigned;
        }
    }
    return assigned;
}

std::string esc_id(std::string_view id) {
    std::string out;
    out.reserve(id.size() + 2);
    append_json_quoted(out, id);
    return out;
}

struct ProcessedRecord {
    std::uint64_t index = 0;
    std::string id;
    std::string output_line;
    SequenceStatus status = SequenceStatus::ParseError;
    std::uint64_t length = 0;
    std::size_t offset = 0;
    std::uint64_t kernel_ns = 0;
    std::uint64_t process_ns = 0;
    bool in_long_bucket = false;
    bool in_short_bucket = false;
};

void append_result_line(std::string& out, const std::string& id,
                       OutputFormat format, SequenceStatus status,
                       std::size_t offset, std::uint64_t length) {
    out.clear();
    if (format == OutputFormat::Jsonl) {
        out.push_back('{');
        out += "\"id\":";
        append_json_quoted(out, id);
        if (status == SequenceStatus::Ok) {
            out += ",\"offset\":";
            out += std::to_string(offset);
        } else {
            out += ",\"offset\":null";
        }
        out += ",\"length\":";
        out += std::to_string(length);
        out += ",\"status\":\"";
        out += sequence_status_name(status);
        out += "\"}\n";
    } else {
        out += id;
        out.push_back('\t');
        if (status == SequenceStatus::Ok) {
            out += std::to_string(offset);
        }
        out.push_back('\t');
        out += std::to_string(length);
        out.push_back('\t');
        out += sequence_status_name(status);
        out.push_back('\n');
    }
}

// Reusable per-worker scratch buffers so the pipeline does not allocate a
// fresh element vector for every sequence.
class SequenceWorker {
public:
    ProcessedRecord process(std::uint64_t index, std::string_view line,
                            const BatchOptions& options) {
        ProcessedRecord record;
        record.index = index;
        const auto process_start = std::chrono::steady_clock::now();

        bool count_mismatch = false;
        const bool parsed = parse_sequence_direct(
            line, options.count_prefix, id_scratch_, values_scratch_,
            count_mismatch);
        record.id = id_scratch_;

        SequenceStatus status = SequenceStatus::Ok;
        if (!parsed || count_mismatch) {
            status = SequenceStatus::ParseError;
        } else if (values_scratch_.empty()) {
            status = SequenceStatus::EmptySequence;
        } else {
            status = SequenceStatus::Ok;
        }
        record.status = status;

        if (status == SequenceStatus::Ok) {
            record.length =
                static_cast<std::uint64_t>(values_scratch_.size());
            const auto kernel_start = std::chrono::steady_clock::now();
            record.offset =
                canonical_start(values_scratch_.data(),
                                values_scratch_.size());
            const auto kernel_end = std::chrono::steady_clock::now();
            record.kernel_ns = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    kernel_end - kernel_start)
                    .count());
            record.in_long_bucket = values_scratch_.size() >= 8192;
            record.in_short_bucket = values_scratch_.size() == 64;
        }

        append_result_line(record.output_line, record.id,
                           options.output_format, record.status,
                           record.offset, record.length);
        const auto process_end = std::chrono::steady_clock::now();
        record.process_ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                process_end - process_start)
                .count());
        return record;
    }

private:
    std::string id_scratch_;
    std::vector<std::int64_t> values_scratch_;
};

void aggregate_record(BatchReport& report,
                      const ProcessedRecord& record) {
    ++report.sequence_count;
    ++report.result_entry_count;
    switch (record.status) {
        case SequenceStatus::Ok:
            ++report.ok_sequence_count;
            report.processed_elements += record.length;
            if (record.in_long_bucket) {
                ++report.long_len_ge_8192_count;
                report.long_kernel_ns_sum += record.kernel_ns;
                report.long_process_ns_sum += record.process_ns;
            }
            if (record.in_short_bucket) {
                ++report.short_len_eq_64_count;
                report.short_kernel_ns_sum += record.kernel_ns;
                report.short_process_ns_sum += record.process_ns;
            }
            break;
        case SequenceStatus::EmptySequence:
            ++report.empty_sequence_count;
            break;
        case SequenceStatus::ParseError:
            ++report.parse_error_count;
            break;
    }
}

// Bounded producer/consumer pipeline.  The main thread owns line reading
// and descriptor handling; workers parse, compute and format.  Records carry
// their input index and are sorted back into input order before writing, so
// result lines match position ids one-to-one.  The job queue is bounded to
// keep peak RSS independent of batch size.
class ParallelProcessor {
public:
    ParallelProcessor(int threads, const BatchOptions& options)
        : options_(options), capacity_(std::max<std::size_t>(8,
                                              static_cast<std::size_t>(threads) * 4)) {
        workers_.reserve(static_cast<std::size_t>(threads));
        for (int t = 0; t < threads; ++t) {
            workers_.emplace_back([this] { worker_loop(); });
        }
    }

    ~ParallelProcessor() { finish(); }

    void submit(std::uint64_t index, std::string line) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            space_cv_.wait(lock, [this] {
                return shutting_down_ || jobs_.size() < capacity_;
            });
            jobs_.push_back(Job{index, std::move(line)});
        }
        work_cv_.notify_one();
    }

    void finish() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (shutting_down_) {
                return;
            }
            shutting_down_ = true;
        }
        work_cv_.notify_all();
        for (std::thread& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        std::sort(records_.begin(), records_.end(),
                  [](const ProcessedRecord& left,
                     const ProcessedRecord& right) {
                      return left.index < right.index;
                  });
    }

    const std::vector<ProcessedRecord>& records() const {
        return records_;
    }

private:
    struct Job {
        std::uint64_t index;
        std::string line;
    };

    void worker_loop() {
        SequenceWorker worker;
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                work_cv_.wait(lock, [this] {
                    return shutting_down_ || !jobs_.empty();
                });
                if (jobs_.empty()) {
                    return;
                }
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            space_cv_.notify_one();

            ProcessedRecord record = worker.process(job.index, job.line, options_);
            {
                std::lock_guard<std::mutex> lock(records_mutex_);
                records_.push_back(std::move(record));
            }
        }
    }

    const BatchOptions& options_;
    std::size_t capacity_;
    std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable space_cv_;
    std::deque<Job> jobs_;
    bool shutting_down_ = false;
    std::vector<std::thread> workers_;

    std::mutex records_mutex_;
    std::vector<ProcessedRecord> records_;
};

}  // namespace

const char* sequence_status_name(SequenceStatus status) {
    switch (status) {
        case SequenceStatus::Ok:
            return "OK";
        case SequenceStatus::EmptySequence:
            return "EMPTY_SEQUENCE";
        case SequenceStatus::ParseError:
            return "PARSE_ERROR";
    }
    return "UNKNOWN";
}

void parse_descriptor_tokens(const std::string& line, DescriptionInfo& info) {
    extract_assignments(std::string_view(line), info);
}

void validate_description(DescriptionInfo& info) {
    info.issues.clear();
    if (!info.sample_rate_present) {
        info.issues.emplace_back("SAMPLE_RATE_MISSING");
    } else if (!std::isfinite(info.sample_rate) ||
               info.sample_rate < kSampleRateMin ||
               info.sample_rate > kSampleRateMax) {
        info.issues.emplace_back("SAMPLE_RATE_OUT_OF_RANGE");
    }
    if (!info.target_frequency_present) {
        info.issues.emplace_back("TARGET_FREQUENCY_MISSING");
    } else if (!std::isfinite(info.target_frequency) ||
               info.target_frequency < kTargetFrequencyMin ||
               info.target_frequency > kTargetFrequencyMax) {
        info.issues.emplace_back("TARGET_FREQUENCY_OUT_OF_RANGE");
    }
}

std::uint64_t peak_rss_bytes() {
    const std::uint64_t hwm = read_proc_status_kb("VmHWM:");
    if (hwm != 0) {
        return hwm * 1024ULL;
    }
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024ULL;
    }
    return 0;
}

std::uint64_t current_rss_bytes() {
    const std::uint64_t rss = read_proc_status_kb("VmRSS:");
    if (rss != 0) {
        return rss * 1024ULL;
    }
    return 0;
}

double BatchReport::long_avg_kernel_ns() const {
    return long_len_ge_8192_count == 0
               ? 0.0
               : static_cast<double>(long_kernel_ns_sum) /
                     static_cast<double>(long_len_ge_8192_count);
}

double BatchReport::short_avg_kernel_ns() const {
    return short_len_eq_64_count == 0
               ? 0.0
               : static_cast<double>(short_kernel_ns_sum) /
                     static_cast<double>(short_len_eq_64_count);
}

double BatchReport::long_short_ratio() const {
    const double short_avg = short_avg_kernel_ns();
    if (short_avg <= 0.0) {
        return 0.0;
    }
    return long_avg_kernel_ns() / short_avg;
}

double BatchReport::long_avg_process_ns() const {
    return long_len_ge_8192_count == 0
               ? 0.0
               : static_cast<double>(long_process_ns_sum) /
                     static_cast<double>(long_len_ge_8192_count);
}

double BatchReport::short_avg_process_ns() const {
    return short_len_eq_64_count == 0
               ? 0.0
               : static_cast<double>(short_process_ns_sum) /
                     static_cast<double>(short_len_eq_64_count);
}

double BatchReport::long_short_process_ratio() const {
    const double short_avg = short_avg_process_ns();
    if (short_avg <= 0.0) {
        return 0.0;
    }
    return long_avg_process_ns() / short_avg;
}

std::string BatchReport::batch_state() const {
    const bool description_bad = !description.valid();
    if (empty_batch && description_bad) {
        return "DESCRIPTION_INVALID_AND_EMPTY_BATCH";
    }
    if (empty_batch) {
        return "EMPTY_BATCH";
    }
    if (description_bad) {
        return "DESCRIPTION_INVALID";
    }
    return "OK";
}

std::string BatchReport::to_json() const {
    std::ostringstream json;
    json << "{\n";
    json << "  \"tool\": \"reed-kernel\",\n";
    json << "  \"input\": " << esc_id(input_path) << ",\n";
    json << "  \"output\": " << esc_id(output_path) << ",\n";
    json << "  \"summary\": " << esc_id(summary_path) << ",\n";
    json << "  \"batch_state\": " << esc_id(batch_state()) << ",\n";
    json << "  \"description\": {\n";
    json << "    \"sample_rate_present\": "
         << (description.sample_rate_present ? "true" : "false") << ",\n";
    json << "    \"target_frequency_present\": "
         << (description.target_frequency_present ? "true" : "false") << ",\n";
    json << "    \"sample_rate\": " << format_double(description.sample_rate)
         << ",\n";
    json << "    \"target_frequency\": "
         << format_double(description.target_frequency) << ",\n";
    json << "    \"status\": \"" << (description.valid() ? "OK" : "INVALID")
         << "\",\n";
    json << "    \"issues\": [";
    for (std::size_t i = 0; i < description.issues.size(); ++i) {
        if (i) {
            json << ", ";
        }
        json << '"' << description.issues[i] << '"';
    }
    json << "]\n  },\n";
    json << "  \"sequence_count\": " << sequence_count << ",\n";
    json << "  \"result_entry_count\": " << result_entry_count << ",\n";
    json << "  \"ok_sequence_count\": " << ok_sequence_count << ",\n";
    json << "  \"empty_sequence_count\": " << empty_sequence_count << ",\n";
    json << "  \"parse_error_count\": " << parse_error_count << ",\n";
    json << "  \"processed_elements\": " << processed_elements << ",\n";
    json << "  \"empty_batch\": " << (empty_batch ? "true" : "false") << ",\n";
    json << "  \"batch_anomaly_count\": " << batch_anomaly_count << ",\n";
    json << "  \"elapsed_seconds\": " << format_double(elapsed_seconds) << ",\n";
    json << "  \"throughput_elements_per_second\": "
         << format_double(throughput_elements_per_second) << ",\n";
    json << "  \"peak_rss_bytes\": " << peak_rss_bytes << ",\n";
    json << "  \"peak_rss_mib\": " << format_double(peak_rss_bytes / 1048576.0)
         << ",\n";
    json << "  \"current_rss_bytes\": " << current_rss_bytes << ",\n";
    json << "  \"kernel_timing\": {\n";
    json << "    \"long_len_ge_8192_count\": " << long_len_ge_8192_count
         << ",\n";
    json << "    \"long_avg_ns\": " << format_double(long_avg_kernel_ns())
         << ",\n";
    json << "    \"short_len_eq_64_count\": " << short_len_eq_64_count << ",\n";
    json << "    \"short_avg_ns\": " << format_double(short_avg_kernel_ns())
         << ",\n";
    json << "    \"long_short_ratio\": " << format_double(long_short_ratio())
         << "\n  },\n";
    json << "  \"process_timing\": {\n";
    json << "    \"long_len_ge_8192_count\": " << long_len_ge_8192_count
         << ",\n";
    json << "    \"long_avg_process_ns\": "
         << format_double(long_avg_process_ns()) << ",\n";
    json << "    \"short_len_eq_64_count\": " << short_len_eq_64_count
         << ",\n";
    json << "    \"short_avg_process_ns\": "
         << format_double(short_avg_process_ns()) << ",\n";
    json << "    \"long_short_process_ratio\": "
         << format_double(long_short_process_ratio()) << "\n  }\n";
    json << "}\n";
    return json.str();
}

std::string BatchReport::to_human_summary() const {
    std::ostringstream out;
    out << "== reed-kernel batch summary ==\n";
    out << "input: " << input_path << '\n';
    out << "output: " << output_path << '\n';
    out << "batch_state: " << batch_state() << '\n';
    out << "description: sample_rate="
        << (description.sample_rate_present
                ? format_double(description.sample_rate)
                : std::string("<missing>"))
        << " target_frequency="
        << (description.target_frequency_present
                ? format_double(description.target_frequency)
                : std::string("<missing>"))
        << " status=" << (description.valid() ? "OK" : "INVALID");
    if (!description.issues.empty()) {
        out << " issues=";
        for (std::size_t i = 0; i < description.issues.size(); ++i) {
            if (i) {
                out << ',';
            }
            out << description.issues[i];
        }
    }
    out << '\n';
    out << "sequences: total=" << sequence_count
        << " ok=" << ok_sequence_count
        << " empty=" << empty_sequence_count
        << " parse_error=" << parse_error_count << '\n';
    out << "processed_elements: " << processed_elements << '\n';
    out << "batch_anomaly_count: " << batch_anomaly_count
        << " (description=" << (description.valid() ? 0 : 1)
        << ", empty_batch=" << (empty_batch ? 1 : 0) << ")\n";
    out << "elapsed_seconds: " << format_double(elapsed_seconds) << '\n';
    out << "throughput_elements_per_second: "
        << format_double(throughput_elements_per_second) << '\n';
    out << "peak_rss: " << peak_rss_bytes << " bytes ("
        << format_double(peak_rss_bytes / 1048576.0) << " MiB)\n";
    if (long_len_ge_8192_count > 0 && short_len_eq_64_count > 0) {
        out << "kernel_time: long(>=8192)_avg_ns="
            << format_double(long_avg_kernel_ns())
            << " (n=" << long_len_ge_8192_count << ") short(==64)_avg_ns="
            << format_double(short_avg_kernel_ns())
            << " (n=" << short_len_eq_64_count << ") kernel_ratio="
            << format_double(long_short_ratio()) << '\n';
        out << "process_time: long(>=8192)_avg_ns="
            << format_double(long_avg_process_ns())
            << " (n=" << long_len_ge_8192_count << ") short(==64)_avg_ns="
            << format_double(short_avg_process_ns())
            << " (n=" << short_len_eq_64_count << ") process_ratio="
            << format_double(long_short_process_ratio()) << '\n';
    }
    return out.str();
}

BatchReport run_batch(const BatchOptions& options) {
    BatchReport report;
    report.input_path = options.input_path;
    report.output_path = options.output_path;
    report.summary_path = options.summary_path;

    const auto wall_start = std::chrono::steady_clock::now();

    const int input_fd = ::open(options.input_path.c_str(), O_RDONLY);
    if (input_fd < 0) {
        report.ok = false;
        report.error = "cannot open input: " + options.input_path + ": " +
                       std::strerror(errno);
        return report;
    }

    const int output_flags = O_WRONLY | O_CREAT | O_TRUNC;
    const int output_fd =
        ::open(options.output_path.c_str(), output_flags, 0644);
    if (output_fd < 0) {
        const std::string message = "cannot open output: " +
                                   options.output_path + ": " +
                                   std::strerror(errno);
        ::close(input_fd);
        report.ok = false;
        report.error = message;
        return report;
    }

    bool io_failed = false;
    std::string io_error_message;
    {
        LineReader reader(input_fd);
        BufferedWriter writer(output_fd);

        // The serial path processes the line view directly (no copy).
        // The parallel path transfers an owned line copy into a bounded
        // queue; each worker reuses its parse/kernel scratch so peak RSS
        // stays proportional to the longest sequence, not the batch.
        std::unique_ptr<ParallelProcessor> parallel;
        if (options.threads > 1) {
            parallel = std::make_unique<ParallelProcessor>(options.threads,
                                                             options);
        }
        SequenceWorker serial_worker;
        std::uint64_t seq_index = 0;

        std::string_view line;
        while (reader.next(line)) {
            // Skip blank lines.
            std::size_t first_non_ws = 0;
            while (first_non_ws < line.size() && is_ws(line[first_non_ws])) {
                ++first_non_ws;
            }
            if (first_non_ws >= line.size()) {
                continue;
            }

            // Metadata / descriptor lines: '#' comments and explicit BATCH lines.
            if (line[first_non_ws] == '#') {
                extract_assignments(line.substr(first_non_ws + 1),
                                    report.description);
                continue;
            }

            // Explicit "BATCH key=value ..." metadata line.
            if (starts_with_word(line, first_non_ws, "batch")) {
                extract_assignments(line, report.description);
                continue;
            }

            // The serial path processes the line view directly (no copy).
            // The parallel path transfers an owned line copy into a bounded
            // queue; each worker reuses its parse/kernel scratch so peak RSS
            // stays proportional to the longest sequence, not the batch.
            if (parallel) {
                parallel->submit(seq_index, std::string(line));
            } else {
                ProcessedRecord record =
                    serial_worker.process(seq_index, line, options);
                aggregate_record(report, record);
                writer.write(record.output_line);
            }
            ++seq_index;
        }

        if (reader.read_error()) {
            io_failed = true;
            io_error_message = "I/O error while reading input: " +
                               std::string(std::strerror(errno));
        }

        if (parallel) {
            // Records are returned sorted by input index, so output order
            // matches the position ids in the batch file exactly.
            parallel->finish();
            for (const ProcessedRecord& record : parallel->records()) {
                aggregate_record(report, record);
                writer.write(record.output_line);
            }
        }

        writer.flush();
        if (writer.write_error()) {
            report.ok = false;
            report.error = "I/O error while reading input or writing output: " +
                           std::string(std::strerror(errno));
        }
    }

    if (io_failed) {
        report.ok = false;
        report.error = io_error_message;
    }

    ::close(input_fd);
    if (::close(output_fd) != 0) {
        if (report.ok) {
            report.ok = false;
            report.error = "cannot close output: " +
                           std::string(std::strerror(errno));
        }
    }

    validate_description(report.description);
    report.empty_batch = report.sequence_count == 0;
    report.batch_anomaly_count =
        static_cast<std::uint64_t>(report.description.valid() ? 0 : 1) +
        static_cast<std::uint64_t>(report.empty_batch ? 1 : 0);

    const auto wall_end = std::chrono::steady_clock::now();
    report.elapsed_seconds =
        std::chrono::duration<double>(wall_end - wall_start).count();
    if (report.elapsed_seconds > 0.0) {
        report.throughput_elements_per_second =
            static_cast<double>(report.processed_elements) /
            report.elapsed_seconds;
    }

    report.peak_rss_bytes = peak_rss_bytes();
    report.current_rss_bytes = current_rss_bytes();

    if (report.ok && !report.summary_path.empty()) {
        const std::string json = report.to_json();
        const int summary_fd =
            ::open(report.summary_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC,
                   0644);
        if (summary_fd < 0) {
            report.ok = false;
            report.error = "cannot open summary: " + report.summary_path +
                           ": " + std::strerror(errno);
            return report;
        }
        std::size_t offset = 0;
        while (offset < json.size()) {
            const ssize_t written =
                ::write(summary_fd, json.data() + offset, json.size() - offset);
            if (written < 0) {
                if (errno == EINTR) {
                    continue;
                }
                report.ok = false;
                report.error = "cannot write summary: " +
                               std::string(std::strerror(errno));
                break;
            }
            offset += static_cast<std::size_t>(written);
        }
        if (::close(summary_fd) != 0 && report.ok) {
            report.ok = false;
            report.error = "cannot close summary: " +
                           std::string(std::strerror(errno));
        }
    }

    return report;
}

}  // namespace reed
