#include "astro/stream_parser.hpp"

#include "astro/codec.hpp"

#include <cstring>
#include <cstdlib>
#include <chrono>
#include <string_view>
#include <vector>

namespace {

bool startsWith(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() &&
           text.compare(0, prefix.size(), prefix) == 0;
}

}  // namespace

namespace astro {

namespace {

std::int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::vector<std::string_view> splitPipe(std::string_view line) {
    std::vector<std::string_view> fields;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= line.size(); ++i) {
        if (i == line.size() || line[i] == '|') {
            fields.push_back(line.substr(start, i - start));
            start = i + 1;
        }
    }
    return fields;
}

bool isBlankLine(std::string_view line) {
    for (char ch : line) {
        if (ch != ' ' && ch != '\t' && ch != '\r') return false;
    }
    return true;
}

}  // namespace

StreamParser::StreamParser(Rectifier& rectifier) : rectifier_(rectifier) {}

void StreamParser::feed(const char* data, std::size_t size) {
    const std::uint64_t chunk_base = bytes_seen_;
    std::size_t pos = 0;
    while (pos < size) {
        const void* newline = std::memchr(data + pos, '\n', size - pos);
        if (newline == nullptr) {
            line_buffer_.append(data + pos, size - pos);
            break;
        }
        const char* nl = static_cast<const char*>(newline);
        const std::size_t nl_pos = static_cast<std::size_t>(nl - data);
        line_buffer_.append(data + pos, nl_pos - pos);
        const std::uint64_t lf_offset = chunk_base + nl_pos;
        ++lines_seen_;
        handleLine(line_buffer_, line_start_, lf_offset);
        line_buffer_.clear();
        line_start_ = lf_offset + 1;
        pos = nl_pos + 1;
    }
    bytes_seen_ += static_cast<std::uint64_t>(size);
}

void StreamParser::finish() {
    if (in_block_) {
        rectifier_.recordTruncated(notice_.target_id, block_start_,
                                    bytes_seen_, notice_.fields);
        in_block_ = false;
        dead_block_ = false;
        notice_ = Notice{};
    } else if (!line_buffer_.empty()) {
        rectifier_.addFinding({
            "TRUNCATED_STREAM", "", "partial line at end of stream",
            line_start_, 0});
    }
    line_buffer_.clear();
}

void StreamParser::handleLine(const std::string& line,
                               std::uint64_t line_start,
                               std::uint64_t line_lf_offset) {
    std::string_view view(line);
    if (!view.empty() && view.back() == '\r') view.remove_suffix(1);

    if (startsWith(view, "END|")) {
        std::string_view doc_id = view.substr(4);
        if (in_block_ && doc_id == notice_.doc_id && !dead_block_) {
            completeBlock(line_lf_offset + 1);
        } else if (in_block_) {
            // A mismatched or invalid block is still located and retained as
            // an explicit truncation/anomaly instead of disappearing.
            rectifier_.addFinding({
                "BAD_END", notice_.target_id,
                "END document id does not match open block", line_start, 0});
            abandonOpenBlock(line_start);
        }
        return;
    }

    if (isBlankLine(view)) return;

    if (startsWith(view, "ASTRO|1|")) {
        if (in_block_) abandonOpenBlock(line_start);
        startBlock(view, line_start);
        return;
    }

    if (in_block_ && !dead_block_) {
        handleFieldLine(view, line_start);
        return;
    }

    std::string target;
    if (startsWith(view, "ASTRO|")) {
        auto parts = splitPipe(view);
        if (parts.size() >= 5) target = std::string(parts[4]);
    }
    rectifier_.addFinding({
        "BAD_TAG", target, "line is not a valid AstroNotify block tag",
        line_start, 0});
}

void StreamParser::startBlock(std::string_view header,
                             std::uint64_t start_offset) {
    in_block_ = true;
    dead_block_ = false;
    block_start_ = start_offset;
    notice_ = Notice{};
    notice_.start_offset = start_offset;

    std::vector<std::string_view> parts = splitPipe(header);
    if (parts.size() != 8 || parts[0] != "ASTRO" || parts[1] != "1") {
        dead_block_ = true;
        rectifier_.addFinding({
            "BAD_TAG", "", "invalid AstroNotify header field count",
            start_offset, 0});
        return;
    }

    notice_.doc_id = std::string(parts[2]);
    notice_.kind = std::string(parts[3]);
    notice_.target_id = std::string(parts[4]);
    notice_.category = std::string(parts[6]);
    notice_.issued_at = std::string(parts[7]);

    char* end = nullptr;
    const std::string revision_text(parts[5]);
    unsigned long long revision = std::strtoull(
        revision_text.c_str(), &end, 10);
    if (end != revision_text.c_str() + revision_text.size() ||
        notice_.doc_id.empty() || notice_.target_id.empty() ||
        notice_.kind.empty()) {
        dead_block_ = true;
        rectifier_.addFinding({
            "BAD_TAG", notice_.target_id, "invalid notice identity/revision",
            start_offset, 0});
        return;
    }
    notice_.revision = static_cast<std::uint64_t>(revision);

    static const std::vector<std::string> allowed_kinds = {
        "CAND", "REV", "CANC", "CONF"};
    bool kind_ok = false;
    for (const std::string& kind : allowed_kinds) {
        if (notice_.kind == kind) kind_ok = true;
    }
    if (!kind_ok) {
        dead_block_ = true;
        rectifier_.addFinding({
            "BAD_TAG", notice_.target_id, "unknown notice kind",
            start_offset, 0});
    }
}

void StreamParser::handleFieldLine(std::string_view line,
                                   std::uint64_t line_start) {
    std::size_t equals = line.find('=');
    if (equals == std::string_view::npos || equals == 0) {
        dead_block_ = true;
        rectifier_.addFinding({
            "BAD_KEY", notice_.target_id,
            "field line must start with a non-empty key followed by =",
            line_start, 0});
        return;
    }

    std::string_view key = line.substr(0, equals);
    for (char ch : key) {
        if (static_cast<unsigned char>(ch) < 0x20) {
            dead_block_ = true;
            rectifier_.addFinding({
                "BAD_KEY", notice_.target_id,
                "field key contains a control character", line_start, 0});
            return;
        }
    }

    std::string_view raw_value = line.substr(equals + 1);
    FieldValue field;
    field.key = std::string(key);
    field.line_offset = line_start;
    field.value_offset = line_start + static_cast<std::uint64_t>(equals + 1);

    DecodeError error;
    if (!decodeEscaped(raw_value, field.text, &error)) {
        dead_block_ = true;
        rectifier_.addFinding({
            error.category, notice_.target_id,
            "invalid escape sequence in field " + field.key,
            field.value_offset + error.value_offset,
            field.value_offset + error.value_offset});
        return;
    }
    notice_.fields.push_back(std::move(field));
}

void StreamParser::completeBlock(std::uint64_t end_exclusive_offset) {
    notice_.end_offset = end_exclusive_offset;
    const std::int64_t arrival_ns = nowNs();
    rectifier_.apply(notice_, arrival_ns);
    in_block_ = false;
    dead_block_ = false;
    notice_ = Notice{};
}

void StreamParser::abandonOpenBlock(
    std::uint64_t replacement_start_offset) {
    rectifier_.recordTruncated(notice_.target_id, block_start_,
                               replacement_start_offset, notice_.fields);
    in_block_ = false;
    dead_block_ = false;
    notice_ = Notice{};
}

}  // namespace astro
