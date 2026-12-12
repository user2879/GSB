#include "gsb/io.h"

#include <charconv>
#include <cctype>
#include <limits>
#include <sstream>
#include <string_view>

#include "gsb/results.h"

namespace gsb {
namespace {

bool is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

std::string lower_ascii(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (unsigned char c : value) {
        result.push_back(static_cast<char>(std::tolower(c)));
    }
    return result;
}

bool parse_hex_payload(std::string_view token, std::uint32_t& bytes, std::string& error) {
    if (token == "-" || token == "_" || token.empty()) {
        bytes = 0;
        return true;
    }
    if (token.size() % 2 != 0) {
        error = "payload hex string has an odd number of digits";
        return false;
    }
    for (char c : token) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) {
            error = "payload is not a hexadecimal byte string";
            return false;
        }
    }
    bytes = static_cast<std::uint32_t>(token.size() / 2);
    return true;
}

bool parse_key_value(std::string_view line, ParsedNoticeLine& out, std::string& error) {
    Notice& notice = out.notice;
    bool have_channel = false;
    bool have_target = false;
    bool have_announce = false;
    bool have_truncate = false;

    std::string normalized = trim(line);
    std::size_t begin = 0;
    while (begin < normalized.size()) {
        std::size_t end = begin;
        while (end < normalized.size() && !is_space(static_cast<unsigned char>(normalized[end]))) {
            ++end;
        }
        std::string_view token(normalized.data() + begin, end - begin);
        std::size_t equals = token.find('=');
        if (equals == std::string_view::npos) {
            equals = token.find(':');
        }
        if (equals == std::string_view::npos || equals == 0 || equals + 1 >= token.size()) {
            error = "malformed key=value notice field: " + std::string(token);
            return false;
        }
        std::string key = lower_ascii(token.substr(0, equals));
        std::string value = trim(token.substr(equals + 1));

        if (key == "channel" || key == "ch") {
            std::uint16_t parsed = 0;
            if (!parse_u16(value, parsed) || parsed > 255) {
                error = "invalid notice channel";
                return false;
            }
            notice.channel = parsed;
            have_channel = true;
        } else if (key == "target_order" || key == "order" || key == "arrive_seq" ||
                   key == "arrival_seq" || key == "instruction_seq" || key == "target") {
            std::uint64_t parsed = 0;
            if (!parse_u64(value, parsed)) {
                error = "invalid notice target order";
                return false;
            }
            notice.target_order = parsed;
            have_target = true;
        } else if (key == "target_tag" || key == "tag" || key == "label") {
            std::uint64_t parsed = 0;
            if (!parse_u64(value, parsed)) {
                error = "invalid notice target tag";
                return false;
            }
            notice.target_tag = parsed;
            have_target = true;
        } else if (key == "announce_seq" || key == "notify_seq" || key == "notification_seq") {
            std::uint64_t parsed = 0;
            if (!parse_u64(value, parsed)) {
                error = "invalid notice announce sequence";
                return false;
            }
            notice.announce_seq = parsed;
            have_announce = true;
        } else if (key == "truncate" || key == "truncate_pos" || key == "truncate_position" ||
                   key == "cut" || key == "cut_pos" || key == "offset" || key == "pos") {
            have_truncate = true;
            out.has_truncate_token = true;
            out.truncate_token = value;
            if (value == "-" || value == "_" || value == "null" || value == "missing") {
                notice.truncate_pos.reset();
            } else {
                std::uint32_t parsed = 0;
                if (!parse_u32(value, parsed)) {
                    error = "invalid notice truncate position";
                    return false;
                }
                notice.truncate_pos = parsed;
            }
        } else {
            error = "unknown notice field: " + key;
            return false;
        }

        begin = end;
        while (begin < normalized.size() && is_space(static_cast<unsigned char>(normalized[begin]))) {
            ++begin;
        }
    }

    if (!have_channel) {
        error = "notice is missing channel";
        return false;
    }
    if (!have_target) {
        error = "notice is missing target order/tag";
        return false;
    }
    if (!have_announce) {
        notice.announce_seq = notice.source_index + 1;
    }
    if (!have_truncate) {
        notice.truncate_pos.reset();
    }
    return true;
}

}  // namespace

std::string trim(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && is_space(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && is_space(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::vector<std::string> split_ws(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t begin = 0;
    while (begin < line.size()) {
        while (begin < line.size() && is_space(static_cast<unsigned char>(line[begin]))) {
            ++begin;
        }
        if (begin == line.size()) {
            break;
        }
        std::size_t end = begin;
        while (end < line.size() && !is_space(static_cast<unsigned char>(line[end]))) {
            ++end;
        }
        fields.emplace_back(line.substr(begin, end - begin));
        begin = end;
    }
    return fields;
}

bool parse_u64(std::string_view text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    std::uint64_t parsed = 0;
    const char* begin = text.data();
    const char* end = begin + text.size();
    auto result = std::from_chars(begin, end, parsed, 10);
    if (result.ec != std::errc() || result.ptr != end) {
        return false;
    }
    value = parsed;
    return true;
}

bool parse_u32(std::string_view text, std::uint32_t& value) {
    std::uint64_t parsed = 0;
    if (!parse_u64(text, parsed) || parsed > std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    value = static_cast<std::uint32_t>(parsed);
    return true;
}

bool parse_u16(std::string_view text, std::uint16_t& value) {
    std::uint64_t parsed = 0;
    if (!parse_u64(text, parsed) || parsed > std::numeric_limits<std::uint16_t>::max()) {
        return false;
    }
    value = static_cast<std::uint16_t>(parsed);
    return true;
}

LineReader::LineReader(std::istream& input, std::size_t max_line_bytes)
    : input_(input), max_line_bytes_(max_line_bytes) {}

bool LineReader::next(std::string& line) {
    if (!std::getline(input_, line)) {
        return false;
    }
    ++line_number_;
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    if (line.size() > max_line_bytes_) {
        error_ = "line " + std::to_string(line_number_) + " exceeds maximum length";
        return false;
    }
    return true;
}

bool parse_directory_header(const std::string& line, BatchHeader& out, std::string& error) {
    std::string value = trim(line);
    if (value.empty() || value[0] != '#') {
        return false;
    }
    value = trim(std::string_view(value).substr(1));
    std::string lowered = lower_ascii(value);
    std::size_t consumed = 0;
    if (lowered.rfind("channels", 0) == 0) {
        consumed = 8;
    } else if (lowered.rfind("channel_count", 0) == 0) {
        consumed = 13;
    } else {
        return false;
    }
    std::string rest = trim(std::string_view(value).substr(consumed));
    if (!rest.empty() && (rest.front() == '=' || rest.front() == ':')) {
        rest = trim(std::string_view(rest).substr(1));
    }
    std::size_t end = 0;
    while (end < rest.size() && !is_space(static_cast<unsigned char>(rest[end]))) {
        ++end;
    }
    std::uint32_t parsed = 0;
    if (end == 0 || !parse_u32(std::string_view(rest).substr(0, end), parsed) || parsed == 0 ||
        parsed > kMaxChannels) {
        error = "invalid channels header";
        return true;
    }
    out.has_declared_channels = true;
    out.declared_channels = parsed;
    return true;
}

bool parse_batch_line(const std::string& line, ParsedBatchLine& out, std::string& error) {
    std::string value = trim(line);
    if (value.empty() || value[0] == '#') {
        error = "not a data line";
        return false;
    }
    std::size_t comment = value.find('#');
    if (comment != std::string::npos) {
        value = trim(std::string_view(value).substr(0, comment));
    }
    std::vector<std::string> fields = split_ws(value);
    if (fields.size() < 3 || fields.size() > 5) {
        error = "batch row must have 3 to 5 fields: channel tag timeout [length] [payload]";
        return false;
    }
    std::uint16_t channel = 0;
    std::uint64_t tag = 0;
    std::uint16_t timeout = 0;
    if (!parse_u16(fields[0], channel) || channel > 255) {
        error = "invalid channel";
        return false;
    }
    if (!parse_u64(fields[1], tag)) {
        error = "invalid instruction tag";
        return false;
    }
    if (!parse_u16(fields[2], timeout)) {
        error = "invalid timeout tier";
        return false;
    }

    std::uint32_t declared_length = 0;
    std::uint32_t actual_length = 0;
    if (fields.size() == 3) {
        actual_length = 0;
    } else if (fields.size() == 4) {
        if (!parse_hex_payload(fields[3], actual_length, error)) {
            return false;
        }
    } else {
        if (!parse_u32(fields[3], declared_length)) {
            error = "invalid declared payload length";
            return false;
        }
        if (!parse_hex_payload(fields[4], actual_length, error)) {
            return false;
        }
        if (declared_length != actual_length) {
            error = "declared payload length does not match hex payload";
            return false;
        }
    }

    if (actual_length > 64) {
        error = "payload length exceeds 64 bytes";
        return false;
    }

    out.channel = channel;
    out.tag = tag;
    out.timeout = timeout;
    out.payload_bytes = static_cast<std::uint8_t>(actual_length);
    return true;
}

bool parse_notice_line(const std::string& line, std::uint64_t source_index,
                       ParsedNoticeLine& out, std::string& error) {
    std::string value = trim(line);
    if (value.empty() || value[0] == '#') {
        error = "not a data line";
        return false;
    }
    std::size_t comment = value.find('#');
    if (comment != std::string::npos) {
        value = trim(std::string_view(value).substr(0, comment));
    }
    out = ParsedNoticeLine{};
    out.notice.source_index = source_index;

    if (value.find('=') != std::string::npos || value.find(':') != std::string::npos) {
        return parse_key_value(value, out, error);
    }

    std::vector<std::string> fields = split_ws(value);
    if (fields.size() != 3 && fields.size() != 4) {
        error = "notice must have 3 fields (channel target_order truncate) or 4 fields "
                "(announce_seq channel target_order truncate)";
        return false;
    }
    std::uint64_t announce_seq = source_index + 1;
    std::size_t base = 0;
    if (fields.size() == 4) {
        if (!parse_u64(fields[0], announce_seq) || announce_seq == 0) {
            error = "invalid notice announce sequence";
            return false;
        }
        base = 1;
    }
    std::uint16_t channel = 0;
    std::uint64_t target_order = 0;
    if (!parse_u16(fields[base], channel) || channel > 255) {
        error = "invalid notice channel";
        return false;
    }
    if (!parse_u64(fields[base + 1], target_order) || target_order == 0) {
        error = "invalid notice target order";
        return false;
    }
    out.notice.announce_seq = announce_seq;
    out.notice.channel = channel;
    out.notice.target_order = target_order;
    out.has_truncate_token = true;
    out.truncate_token = fields[base + 2];
    if (out.truncate_token == "-" || out.truncate_token == "_" || out.truncate_token == "null" ||
        out.truncate_token == "missing") {
        out.notice.truncate_pos.reset();
    } else {
        std::uint32_t truncate = 0;
        if (!parse_u32(out.truncate_token, truncate)) {
            error = "invalid notice truncate position";
            return false;
        }
        out.notice.truncate_pos = truncate;
    }
    return true;
}

}  // namespace gsb
