#include "gsb/pipeline.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "file_format.h"
#include "gsb/io.h"
#include "gsb/results.h"
#include "gsb/tag_index.h"

namespace gsb {
namespace {

constexpr const char* kCompleteMarker = "COMPLETE";
constexpr const char* kSealedMarker = "SEALED";
constexpr const char* kResultsText = "results.tsv";
constexpr const char* kResultsBinary = "results.bin";
constexpr const char* kChannelsText = "channels.tsv";
constexpr const char* kAbortsText = "aborts.tsv";
constexpr const char* kSummaryJson = "summary.json";
constexpr const char* kChunksDirectory = "chunks";
constexpr const char* kNoticesDirectory = "notices";

class FileLock {
public:
    FileLock(const std::string& directory, std::string& error) {
        std::error_code ec;
        std::filesystem::create_directories(directory, ec);
        if (ec) {
            error = "cannot create spool directory: " + directory;
            return;
        }
        const std::string path = (std::filesystem::path(directory) / ".lock").string();
        fd_ = ::open(path.c_str(), O_CREAT | O_RDWR, 0644);
        if (fd_ < 0) {
            error = "cannot open spool lock: " + path;
            return;
        }
        if (::flock(fd_, LOCK_EX) != 0) {
            error = "cannot acquire spool lock";
            ::close(fd_);
            fd_ = -1;
        }
    }

    ~FileLock() {
        if (fd_ >= 0) {
            ::flock(fd_, LOCK_UN);
            ::close(fd_);
        }
    }

    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

    bool ok() const { return fd_ >= 0; }

private:
    int fd_ = -1;
};

struct StagedChunk {
    std::uint64_t offset = 0;
    std::uint64_t sequence = 0;
    std::uintmax_t bytes = 0;
    std::string path;
};

std::uint64_t fnv1a_file(const std::string& path, std::uint64_t& bytes, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open file: " + path;
        return 0;
    }
    std::uint64_t hash = 1469598103934665603ull;
    bytes = 0;
    std::array<char, 1u << 20> buffer{};
    while (in) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        std::streamsize got = in.gcount();
        for (std::streamsize i = 0; i < got; ++i) {
            hash ^= static_cast<unsigned char>(buffer[static_cast<std::size_t>(i)]);
            hash *= 1099511628211ull;
        }
        bytes += static_cast<std::uint64_t>(got);
    }
    if (!in.eof()) {
        error = "read failed: " + path;
        return 0;
    }
    return hash;
}

bool parse_component(const std::string& name, std::string_view prefix, std::uint64_t& value) {
    if (name.rfind(prefix, 0) != 0) {
        return false;
    }
    std::size_t begin = prefix.size();
    std::size_t end = name.find_first_of("._", begin);
    if (end == std::string::npos || end == begin) {
        return false;
    }
    return parse_u64(std::string_view(name).substr(begin, end - begin), value);
}

bool copy_file_atomic(const std::string& source, const std::string& destination,
                      std::string& error) {
    const std::string temporary = destination + ".tmp." + std::to_string(::getpid());
    {
        std::ifstream in(source, std::ios::binary);
        if (!in) {
            error = "cannot open input file: " + source;
            return false;
        }
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot create staged file: " + temporary;
            return false;
        }
        std::array<char, 1u << 20> buffer{};
        while (in) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            std::streamsize got = in.gcount();
            if (got > 0) {
                out.write(buffer.data(), got);
                if (!out) {
                    error = "failed while staging file: " + source;
                    return false;
                }
            }
        }
        if (!in.eof() || !out) {
            error = "failed while reading input file: " + source;
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temporary, destination, ec);
    if (ec) {
        std::filesystem::remove(temporary);
        error = "cannot publish staged file: " + destination;
        return false;
    }
    return true;
}

class ConcatStreamBuffer final : public std::streambuf {
public:
    explicit ConcatStreamBuffer(std::vector<std::string> paths) : paths_(std::move(paths)) {}

protected:
    int_type underflow() override {
        while (true) {
            if (!current_) {
                if (next_path_ >= paths_.size()) {
                    return traits_type::eof();
                }
                current_ = std::make_unique<std::ifstream>(paths_[next_path_++], std::ios::binary);
                if (!*current_) {
                    return traits_type::eof();
                }
            }
            current_->read(buffer_, static_cast<std::streamsize>(sizeof(buffer_)));
            std::streamsize got = current_->gcount();
            if (got > 0) {
                setg(buffer_, buffer_, buffer_ + got);
                return traits_type::to_int_type(*gptr());
            }
            if (!current_->eof()) {
                return traits_type::eof();
            }
            current_.reset();
        }
    }

private:
    std::vector<std::string> paths_;
    std::size_t next_path_ = 0;
    std::unique_ptr<std::ifstream> current_;
    char buffer_[1u << 20]{};
};

struct RecordWriter {
    explicit RecordWriter(const std::string& path) : out(path, std::ios::binary | std::ios::trunc) {
        buffer.reserve(8192);
    }

    bool push(const SpoolRecord& record) {
        buffer.push_back(record);
        if (buffer.size() == buffer.capacity()) {
            return flush();
        }
        return true;
    }

    bool flush() {
        if (buffer.empty()) {
            return static_cast<bool>(out);
        }
        out.write(reinterpret_cast<const char*>(buffer.data()),
                  static_cast<std::streamsize>(buffer.size() * sizeof(SpoolRecord)));
        buffer.clear();
        return static_cast<bool>(out);
    }

    std::ofstream out;
    std::vector<SpoolRecord> buffer;
};

struct ParsedBatch {
    std::uint64_t instructions = 0;
    std::uint64_t payload_bytes = 0;
    std::uint32_t max_payload_bytes = 0;
    std::uint32_t channel_count = 0;
    std::uint32_t max_channel = 0;
    bool have_record = false;
    bool declared_channels = false;
    std::uint64_t min_tag = 0;
    std::uint64_t max_tag = 0;
    std::vector<bool> present;
};

bool parse_batch_stream(std::istream& input, const std::string& records_path,
                        std::uint32_t requested_channels, ParsedBatch& batch,
                        std::string& error) {
    std::ofstream check(records_path, std::ios::binary | std::ios::trunc);
    if (!check) {
        error = "cannot create record spool";
        return false;
    }
    check.close();

    RecordWriter writer(records_path);
    LineReader reader(input);
    BatchHeader header;
    std::string line;
    while (reader.next(line)) {
        std::string value = trim(line);
        if (value.empty()) {
            continue;
        }
        if (value[0] == '#') {
            std::string header_error;
            if (parse_directory_header(value, header, header_error)) {
                if (!header_error.empty()) {
                    error = "line " + std::to_string(reader.line_number()) + ": " + header_error;
                    return false;
                }
                batch.declared_channels = true;
            }
            continue;
        }

        ParsedBatchLine parsed;
        std::string line_error;
        if (!parse_batch_line(value, parsed, line_error)) {
            error = "batch line " + std::to_string(reader.line_number()) + ": " + line_error;
            return false;
        }
        if (header.has_declared_channels && parsed.channel >= header.declared_channels) {
            error = "batch line " + std::to_string(reader.line_number()) +
                    ": channel is outside the declared channel range";
            return false;
        }
        if (requested_channels != 0 && parsed.channel >= requested_channels) {
            error = "batch line " + std::to_string(reader.line_number()) +
                    ": channel is outside --channels";
            return false;
        }
        if (batch.instructions == std::numeric_limits<std::uint32_t>::max()) {
            error = "instruction count exceeds the supported 32-bit order range";
            return false;
        }

        SpoolRecord record;
        record.tag = parsed.tag;
        record.channel = parsed.channel;
        record.timeout = parsed.timeout;
        record.payload_bytes = parsed.payload_bytes;
        if (!writer.push(record)) {
            error = "failed to write record spool";
            return false;
        }

        if (!batch.have_record) {
            batch.min_tag = parsed.tag;
            batch.max_tag = parsed.tag;
            batch.have_record = true;
        } else {
            batch.min_tag = std::min(batch.min_tag, parsed.tag);
            batch.max_tag = std::max(batch.max_tag, parsed.tag);
        }
        batch.max_channel = std::max<std::uint32_t>(batch.max_channel, parsed.channel);
        batch.payload_bytes += parsed.payload_bytes;
        batch.max_payload_bytes = std::max<std::uint32_t>(batch.max_payload_bytes,
                                                           parsed.payload_bytes);
        ++batch.instructions;
    }
    std::string reader_error = reader.take_error();
    if (!reader_error.empty()) {
        error = reader_error;
        return false;
    }
    if (!writer.flush()) {
        error = "failed to flush record spool";
        return false;
    }

    std::uint32_t inferred = batch.have_record ? batch.max_channel + 1 : 0;
    if (header.has_declared_channels) {
        inferred = header.declared_channels;
    }
    if (requested_channels != 0) {
        inferred = requested_channels;
    }
    batch.channel_count = inferred;
    batch.present.assign(batch.channel_count, batch.declared_channels || requested_channels != 0);
    if (!batch.declared_channels && requested_channels == 0) {
        batch.present.assign(batch.channel_count, false);
    }
    if (batch.have_record) {
        // present[] is filled below by a second lightweight read only when the
        // channel count was inferred. This avoids retaining per-record channel
        // bits in memory during parsing.
        std::ifstream in(records_path, std::ios::binary);
        SpoolRecord record;
        while (in.read(reinterpret_cast<char*>(&record), sizeof(record))) {
            if (record.channel < batch.present.size()) {
                batch.present[record.channel] = true;
            }
        }
        if (!in.eof()) {
            error = "failed to re-read record spool";
            return false;
        }
    }
    return true;
}

bool read_record_at(std::ifstream& records, std::uint64_t order, SpoolRecord& record) {
    if (order == 0) {
        return false;
    }
    const std::uint64_t offset = (order - 1) * sizeof(SpoolRecord);
    if (offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        return false;
    }
    records.clear();
    records.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    return static_cast<bool>(records.read(reinterpret_cast<char*>(&record), sizeof(record)));
}

struct NoticeSource {
    std::string file;
    std::uint64_t line = 0;
};

bool read_notices(const std::vector<std::string>& files, AbortPlan& plan,
                  std::vector<NoticeSource>& sources, std::string& error) {
    std::uint64_t source_index = 0;
    for (const std::string& path : files) {
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            error = "cannot open notice file: " + path;
            return false;
        }
        LineReader reader(input);
        std::string line;
        while (reader.next(line)) {
            std::string value = trim(line);
            if (value.empty() || value[0] == '#') {
                continue;
            }
            ParsedNoticeLine parsed;
            std::string line_error;
            if (!parse_notice_line(value, source_index, parsed, line_error)) {
                error = path + ":" + std::to_string(reader.line_number()) + ": " + line_error;
                return false;
            }
            plan.add(parsed.notice);
            sources.push_back(NoticeSource{path, reader.line_number()});
            ++source_index;
        }
        std::string reader_error = reader.take_error();
        if (!reader_error.empty()) {
            error = path + ": " + reader_error;
            return false;
        }
    }
    return true;
}

void append_u64(std::string& out, std::uint64_t value) { out += format_u64(value); }

bool collect_chunks(const std::string& spool, std::vector<StagedChunk>& chunks,
                    bool& offset_mode, std::string& error) {
    const std::filesystem::path directory = std::filesystem::path(spool) / kChunksDirectory;
    std::error_code ec;
    if (!std::filesystem::exists(directory, ec)) {
        return true;
    }
    std::vector<StagedChunk> offset_chunks;
    std::vector<StagedChunk> append_chunks;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        if (ec) {
            error = "cannot enumerate staged chunks";
            return false;
        }
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        std::uint64_t number = 0;
        if (parse_component(name, "offset_", number)) {
            offset_chunks.push_back(StagedChunk{number, 0, entry.file_size(), entry.path().string()});
        } else if (parse_component(name, "append_", number)) {
            append_chunks.push_back(StagedChunk{0, number, entry.file_size(),
                                                entry.path().string()});
        }
    }
    if (!offset_chunks.empty() && !append_chunks.empty()) {
        error = "spool mixes offset-addressed and append-addressed chunks";
        return false;
    }
    if (!offset_chunks.empty()) {
        std::sort(offset_chunks.begin(), offset_chunks.end(),
                  [](const StagedChunk& lhs, const StagedChunk& rhs) {
                      return lhs.offset < rhs.offset;
                  });
        std::uint64_t expected = 0;
        for (const StagedChunk& chunk : offset_chunks) {
            if (chunk.offset != expected) {
                error = "staged chunks do not form one contiguous byte range (expected offset " +
                        format_u64(expected) + ", found " + format_u64(chunk.offset) + ")";
                return false;
            }
            expected += chunk.bytes;
        }
        chunks = std::move(offset_chunks);
        offset_mode = true;
    } else {
        std::sort(append_chunks.begin(), append_chunks.end(),
                  [](const StagedChunk& lhs, const StagedChunk& rhs) {
                      return lhs.sequence < rhs.sequence;
                  });
        chunks = std::move(append_chunks);
        offset_mode = false;
    }
    return true;
}

bool collect_notice_files(const std::string& spool, std::vector<std::string>& files,
                          std::string& error) {
    const std::filesystem::path directory = std::filesystem::path(spool) / kNoticesDirectory;
    std::error_code ec;
    if (!std::filesystem::exists(directory, ec)) {
        return true;
    }
    std::vector<std::pair<std::uint64_t, std::string>> ordered;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        if (ec) {
            error = "cannot enumerate staged notices";
            return false;
        }
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        std::uint64_t sequence = 0;
        if (parse_component(name, "notice_", sequence)) {
            ordered.emplace_back(sequence, entry.path().string());
        }
    }
    std::sort(ordered.begin(), ordered.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.first < rhs.first;
    });
    for (auto& item : ordered) {
        files.push_back(std::move(item.second));
    }
    return true;
}

std::string timestamp_token() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::to_string(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

bool write_text_file(const std::string& path, const std::string& text, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    out << text;
    if (!out) {
        error = "failed while writing " + path;
        return false;
    }
    return true;
}

bool finalize_into_temp(const PipelineOptions& options, const std::string& spool,
                        const std::string& temporary_output,
                        const std::vector<std::string>& batch_sources,
                        const std::vector<std::string>& notice_sources,
                        PipelineResult& result, std::string& error) {
    std::unique_ptr<std::istream> owned_stream;
    std::unique_ptr<ConcatStreamBuffer> concat_buffer;
    std::unique_ptr<std::ifstream> direct_stream;
    std::istream* batch_stream = nullptr;
    if (!batch_sources.empty()) {
        concat_buffer = std::make_unique<ConcatStreamBuffer>(batch_sources);
        owned_stream = std::make_unique<std::istream>(concat_buffer.get());
        batch_stream = owned_stream.get();
    } else {
        direct_stream = std::make_unique<std::ifstream>(options.direct_batch, std::ios::binary);
        if (!*direct_stream) {
            error = "cannot open batch file: " + options.direct_batch;
            return false;
        }
        batch_stream = direct_stream.get();
    }

    ParsedBatch batch;
    const std::string records_path = (std::filesystem::path(temporary_output) /
                                      kSpoolRecordsName).string();
    if (!parse_batch_stream(*batch_stream, records_path, options.channel_count, batch, error)) {
        return false;
    }
    result.instructions = batch.instructions;

    TagIndex index;
    if (!index.build(records_path, batch.instructions, temporary_output, error)) {
        return false;
    }

    std::vector<std::string> all_notice_files = notice_sources;
    for (const std::string& path : options.direct_notices) {
        all_notice_files.push_back(path);
    }
    AbortPlan plan(batch.channel_count, batch.present);
    std::vector<NoticeSource> parsed_notice_sources;
    if (!read_notices(all_notice_files, plan, parsed_notice_sources, error)) {
        return false;
    }
    result.notices = parsed_notice_sources.size();

    std::ifstream probe_stream(records_path, std::ios::binary);
    if (!probe_stream) {
        error = "cannot reopen record spool for notice resolution";
        return false;
    }
    auto probe = [&](std::uint64_t order, RecordMeta& meta) {
        SpoolRecord record;
        if (!read_record_at(probe_stream, order, record)) {
            return false;
        }
        meta.channel = record.channel;
        meta.timeout = record.timeout;
        meta.payload_bytes = record.payload_bytes;
        return true;
    };
    auto tag_lookup = [&](std::uint64_t tag, std::uint64_t& order) {
        return index.lookup(tag, order);
    };
    std::vector<NoticeResolution> resolutions = plan.resolve(probe, tag_lookup);

    for (const NoticeResolution& resolution : resolutions) {
        if (resolution.code == NoticeCode::Applied) {
            ++result.applied_notices;
        } else {
            ++result.ineffective_notices;
        }
    }

    {
        BufferedWriter aborts((std::filesystem::path(temporary_output) / kAbortsText).string());
        aborts.write("notice_index\tsource_line\tannounce_seq\tchannel\ttarget_order\ttarget_tag\t"
                     "truncate_pos\toutcome\ttarget_payload_bytes\n");
        for (std::size_t i = 0; i < resolutions.size(); ++i) {
            const NoticeResolution& r = resolutions[i];
            const NoticeSource& source = parsed_notice_sources[i];
            aborts.write(format_u64(i)).put('\t');
            aborts.write(format_u64(source.line)).put('\t');
            aborts.write(format_u64(r.announce_seq)).put('\t');
            aborts.write(format_u64(r.channel)).put('\t');
            if (r.target_order != 0) {
                aborts.write(format_u64(r.target_order));
            } else {
                aborts.put('-');
            }
            aborts.put('\t');
            if (r.has_target_tag) {
                aborts.write(format_u64(r.target_tag));
            } else {
                aborts.put('-');
            }
            aborts.put('\t');
            if (r.truncate_pos != kNoTruncation) {
                aborts.write(format_u32(r.truncate_pos));
            } else {
                aborts.put('-');
            }
            aborts.put('\t').write(notice_code_name(r.code)).put('\t');
            aborts.write(format_u32(r.target_payload_bytes)).put('\n');
        }
        aborts.close();
        if (!aborts.good()) {
            error = aborts.error();
            return false;
        }
    }

    std::ifstream records(records_path, std::ios::binary);
    std::ofstream binary_results(
        (std::filesystem::path(temporary_output) / kResultsBinary).string(),
        std::ios::binary | std::ios::trunc);
    if (!records || !binary_results) {
        error = "cannot create result files";
        return false;
    }
    BufferedWriter text_results(
        (std::filesystem::path(temporary_output) / kResultsText).string());
    text_results.write("order\ttag\tchannel\ttimeout\tpayload_bytes\tstatus\ttruncate_pos\n");

    std::array<ChannelCounts, kMaxChannels> counts{};
    std::string line;
    line.reserve(128);
    for (std::uint64_t order = 1; order <= batch.instructions; ++order) {
        SpoolRecord record;
        if (!records.read(reinterpret_cast<char*>(&record), sizeof(record))) {
            error = "record spool became unreadable during result emission";
            return false;
        }
        std::uint32_t truncate_pos = kNoTruncation;
        FinalStatus status = decide_status(plan.cut(record.channel), order, &truncate_pos);
        ChannelCounts& channel_counts = counts[record.channel];
        switch (status) {
        case FinalStatus::Completed:
            ++channel_counts.completed;
            break;
        case FinalStatus::Aborted:
            ++channel_counts.aborted;
            break;
        case FinalStatus::NotStarted:
            ++channel_counts.not_started;
            break;
        }

        line.clear();
        append_u64(line, order);
        line.push_back('\t');
        append_u64(line, record.tag);
        line.push_back('\t');
        append_u64(line, record.channel);
        line.push_back('\t');
        append_u64(line, record.timeout);
        line.push_back('\t');
        append_u64(line, record.payload_bytes);
        line.push_back('\t');
        line.append(status_name(status));
        line.push_back('\t');
        if (truncate_pos == kNoTruncation) {
            line.push_back('-');
        } else {
            append_u64(line, truncate_pos);
        }
        line.push_back('\n');
        text_results.write(line);

        ResultDiskRecord disk;
        disk.channel = record.channel;
        disk.status = static_cast<std::uint8_t>(status);
        disk.payload_bytes = record.payload_bytes;
        disk.truncate_pos = truncate_pos;
        disk.timeout = record.timeout;
        disk.reserved = 0;
        binary_results.write(reinterpret_cast<const char*>(&disk), sizeof(disk));
        if (!binary_results) {
            error = "failed to write compact result file";
            return false;
        }
    }
    text_results.close();
    binary_results.close();
    if (!text_results.good()) {
        error = text_results.error();
        return false;
    }
    if (!binary_results) {
        error = "failed to close compact result file";
        return false;
    }

    std::uint64_t completed = 0;
    std::uint64_t aborted = 0;
    std::uint64_t not_started = 0;
    {
        BufferedWriter channels(
            (std::filesystem::path(temporary_output) / kChannelsText).string());
        channels.write("channel\tcompleted\taborted\tnot_started\ttotal\n");
        for (std::uint32_t channel = 0; channel < batch.channel_count; ++channel) {
            const ChannelCounts& c = counts[channel];
            channels.write(format_u64(channel)).put('\t');
            channels.write(format_u64(c.completed)).put('\t');
            channels.write(format_u64(c.aborted)).put('\t');
            channels.write(format_u64(c.not_started)).put('\t');
            channels.write(format_u64(c.total())).put('\n');
            completed += c.completed;
            aborted += c.aborted;
            not_started += c.not_started;
        }
        channels.close();
        if (!channels.good()) {
            error = channels.error();
            return false;
        }
    }
    if (completed + aborted + not_started != batch.instructions) {
        error = "internal count mismatch while writing channel summary";
        return false;
    }

    {
        std::ostringstream summary;
        summary << "{\n"
                << "  \"schema\": \"gsb-dispatch-snapshot-v1\",\n"
                << "  \"instructions\": " << batch.instructions << ",\n"
                << "  \"channels\": " << batch.channel_count << ",\n"
                << "  \"notices\": " << resolutions.size() << ",\n"
                << "  \"applied_notices\": " << result.applied_notices << ",\n"
                << "  \"ineffective_notices\": " << result.ineffective_notices << ",\n"
                << "  \"completed\": " << completed << ",\n"
                << "  \"aborted\": " << aborted << ",\n"
                << "  \"not_started\": " << not_started << ",\n"
                << "  \"min_tag\": " << batch.min_tag << ",\n"
                << "  \"max_tag\": " << batch.max_tag << ",\n"
                << "  \"payload_bytes\": " << batch.payload_bytes << ",\n"
                << "  \"max_payload_bytes\": " << batch.max_payload_bytes << ",\n"
                << "  \"effective_cuts\": [";
        bool first = true;
        for (std::uint32_t channel = 0; channel < plan.channel_count(); ++channel) {
            const CutPoint& cut = plan.cut(static_cast<std::uint16_t>(channel));
            if (!cut.active) {
                continue;
            }
            if (!first) {
                summary << ',';
            }
            first = false;
            summary << "{\"channel\":" << channel << ",\"target_order\":" << cut.target_order
                    << ",\"truncate_pos\":" << cut.truncate_pos
                    << ",\"announce_seq\":" << cut.announce_seq << '}';
        }
        summary << "]\n}\n";
        if (!write_text_file((std::filesystem::path(temporary_output) / kSummaryJson).string(),
                             summary.str(), error)) {
            return false;
        }
    }

    std::error_code ec;
    std::filesystem::remove((std::filesystem::path(temporary_output) / kSpoolRecordsName), ec);
    write_text_file((std::filesystem::path(temporary_output) / kCompleteMarker).string(),
                    std::string("finalized source=") + spool + "\n", error);
    return error.empty();
}

}  // namespace

int stage_chunk(const std::string& spool_directory, const std::string& chunk_path,
                std::uint64_t offset, bool use_offset, std::string& error) {
    FileLock lock(spool_directory, error);
    if (!lock.ok()) {
        return 2;
    }
    if (std::filesystem::exists(std::filesystem::path(spool_directory) / kSealedMarker)) {
        error = "spool is sealed by a completed snapshot; stage later segments into a new spool";
        return 2;
    }
    const std::filesystem::path chunk_dir = std::filesystem::path(spool_directory) / kChunksDirectory;
    std::error_code ec;
    std::filesystem::create_directories(chunk_dir, ec);
    if (ec) {
        error = "cannot create chunk staging directory";
        return 2;
    }

    std::uint64_t bytes = 0;
    const std::uint64_t hash = fnv1a_file(chunk_path, bytes, error);
    if (!error.empty()) {
        return 2;
    }

    std::string filename;
    if (use_offset) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "offset_%020llu.chunk",
                      static_cast<unsigned long long>(offset));
        filename = buffer;
    } else {
        std::uint64_t sequence = 0;
        for (const auto& entry : std::filesystem::directory_iterator(chunk_dir, ec)) {
            if (ec) {
                break;
            }
            if (!entry.is_regular_file()) {
                continue;
            }
            std::uint64_t parsed = 0;
            if (parse_component(entry.path().filename().string(), "append_", parsed)) {
                sequence = std::max(sequence, parsed + 1);
            }
        }
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "append_%020llu.chunk",
                      static_cast<unsigned long long>(sequence));
        filename = buffer;
    }
    const std::string destination = (chunk_dir / filename).string();
    if (std::filesystem::exists(destination)) {
        std::uint64_t existing_bytes = 0;
        std::string existing_error;
        const std::uint64_t existing_hash = fnv1a_file(destination, existing_bytes, existing_error);
        if (!existing_error.empty()) {
            error = existing_error;
            return 2;
        }
        if (existing_bytes == bytes && existing_hash == hash) {
            return 0;
        }
        error = "a different chunk is already staged at this position";
        return 2;
    }
    if (!copy_file_atomic(chunk_path, destination, error)) {
        return 2;
    }
    return 0;
}

int stage_notices(const std::string& spool_directory, const std::string& notices_path,
                  std::string& error) {
    FileLock lock(spool_directory, error);
    if (!lock.ok()) {
        return 2;
    }
    if (std::filesystem::exists(std::filesystem::path(spool_directory) / kSealedMarker)) {
        error = "spool is sealed by a completed snapshot; stage later notices into a new spool";
        return 2;
    }
    const std::filesystem::path notice_dir =
        std::filesystem::path(spool_directory) / kNoticesDirectory;
    std::error_code ec;
    std::filesystem::create_directories(notice_dir, ec);
    if (ec) {
        error = "cannot create notice staging directory";
        return 2;
    }
    std::uint64_t bytes = 0;
    const std::uint64_t hash = fnv1a_file(notices_path, bytes, error);
    if (!error.empty()) {
        return 2;
    }
    std::uint64_t sequence = 0;
    char hash_text[32];
    std::snprintf(hash_text, sizeof(hash_text), "%016llx",
                  static_cast<unsigned long long>(hash));
    for (const auto& entry : std::filesystem::directory_iterator(notice_dir, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_regular_file()) {
            continue;
        }
        std::uint64_t parsed = 0;
        const std::string name = entry.path().filename().string();
        if (parse_component(name, "notice_", parsed)) {
            sequence = std::max(sequence, parsed + 1);
            if (name.find(hash_text) != std::string::npos) {
                return 0;
            }
        }
    }
    if (ec) {
        error = "cannot enumerate staged notices";
        return 2;
    }
    char name[96];
    std::snprintf(name, sizeof(name), "notice_%020llu_%s.txt",
                  static_cast<unsigned long long>(sequence), hash_text);
    if (!copy_file_atomic(notices_path, (notice_dir / name).string(), error)) {
        return 2;
    }
    return 0;
}

PipelineResult finalize(const PipelineOptions& options) {
    auto started = std::chrono::steady_clock::now();
    PipelineResult result;
    std::string error;
    FileLock lock(options.spool_directory, error);
    if (!lock.ok()) {
        result.error = error;
        return result;
    }

    const std::filesystem::path output = std::filesystem::absolute(options.output_directory);
    const std::filesystem::path complete = output / kCompleteMarker;
    std::error_code ec;
    if (std::filesystem::exists(complete, ec)) {
        write_text_file((std::filesystem::path(options.spool_directory) / kSealedMarker).string(),
                        std::string("sealed output=") + output.string() + "\n", error);
        result.ok = true;
        result.already_finalized = true;
        result.elapsed_ms = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - started)
                                .count();
        return result;
    }
    if (std::filesystem::exists(output, ec)) {
        bool empty_directory = false;
        if (std::filesystem::is_directory(output, ec)) {
            std::filesystem::directory_iterator iterator(output, ec);
            empty_directory = !ec && iterator == std::filesystem::directory_iterator();
        }
        if (!empty_directory) {
            result.error = "output directory exists but is not a completed snapshot; refusing to "
                           "rewrite delivered conclusions: " + output.string();
            return result;
        }
        std::filesystem::remove(output, ec);
        if (ec) {
            result.error = "cannot replace empty output directory: " + output.string();
            return result;
        }
    }

    std::vector<StagedChunk> chunks;
    bool offset_mode = false;
    if (!collect_chunks(options.spool_directory, chunks, offset_mode, error)) {
        result.error = error;
        return result;
    }
    std::vector<std::string> batch_sources;
    for (const StagedChunk& chunk : chunks) {
        batch_sources.push_back(chunk.path);
    }
    if (batch_sources.empty() && options.direct_batch.empty()) {
        result.error = "no batch data has been staged";
        return result;
    }
    std::vector<std::string> staged_notice_files;
    if (!collect_notice_files(options.spool_directory, staged_notice_files, error)) {
        result.error = error;
        return result;
    }

    std::filesystem::create_directories(output.parent_path(), ec);
    if (ec) {
        result.error = "cannot create output parent directory";
        return result;
    }
    const std::string temporary_output =
        (output.parent_path() /
         (output.filename().string() + ".tmp." + std::to_string(::getpid()) + "." +
          timestamp_token()))
            .string();
    std::filesystem::remove_all(temporary_output, ec);
    std::filesystem::create_directories(temporary_output, ec);
    if (ec) {
        result.error = "cannot create temporary output directory";
        return result;
    }

    const bool ok = finalize_into_temp(options, options.spool_directory, temporary_output,
                                       batch_sources, staged_notice_files, result, error);
    if (!ok) {
        std::filesystem::remove_all(temporary_output, ec);
        result.error = error;
        return result;
    }
    std::filesystem::rename(temporary_output, output, ec);
    if (ec) {
        std::filesystem::remove_all(temporary_output, ec);
        result.error = "cannot atomically publish output snapshot: " + error;
        return result;
    }
    if (!write_text_file((std::filesystem::path(options.spool_directory) / kSealedMarker).string(),
                         std::string("sealed output=") + output.string() + "\n", error)) {
        result.error = error;
        return result;
    }
    result.ok = true;
    result.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                                  started)
                            .count();
    return result;
}

int query_tag(const std::string& output_directory, std::uint64_t tag, std::string& json,
              std::string& error) {
    const std::filesystem::path output = std::filesystem::absolute(output_directory);
    std::error_code ec;
    if (!std::filesystem::exists(output / kCompleteMarker, ec)) {
        error = "snapshot is not finalized";
        return 2;
    }
    TagIndex index;
    if (!index.load(output.string(), error)) {
        return 2;
    }
    std::uint64_t order = 0;
    if (!index.lookup(tag, order)) {
        json = "{\"tag\":" + format_u64(tag) +
               ",\"registered\":false,\"conclusion\":\"NOT_REGISTERED\"}\n";
        return 0;
    }
    std::ifstream results((output / kResultsBinary).string(), std::ios::binary);
    if (!results) {
        error = "compact result file is missing";
        return 2;
    }
    const std::uint64_t offset = (order - 1) * sizeof(ResultDiskRecord);
    if (offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        error = "lookup order is out of range";
        return 2;
    }
    results.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    ResultDiskRecord record;
    if (!results.read(reinterpret_cast<char*>(&record), sizeof(record))) {
        error = "compact result record is missing";
        return 2;
    }
    if (record.status > static_cast<std::uint8_t>(FinalStatus::NotStarted)) {
        error = "compact result record is corrupt";
        return 2;
    }
    json = "{\"tag\":" + format_u64(tag) + ",\"registered\":true,\"order\":" +
           format_u64(order) + ",\"channel\":" + format_u64(record.channel) +
           ",\"status\":\"" + status_name(static_cast<FinalStatus>(record.status)) +
           "\",\"truncate_pos\":";
    if (record.truncate_pos == kNoTruncation) {
        json += "null";
    } else {
        json += format_u32(record.truncate_pos);
    }
    json += "}\n";
    return 0;
}

}  // namespace gsb
