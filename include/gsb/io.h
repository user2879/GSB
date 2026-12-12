#pragma once

#include <cstdint>
#include <istream>
#include <optional>
#include <string>
#include <vector>

#include "gsb/kernel.h"

namespace gsb {

struct BatchHeader {
    bool has_declared_channels = false;
    std::uint32_t declared_channels = 0;
};

struct ParsedBatchLine {
    std::uint16_t channel = 0;
    std::uint64_t tag = 0;
    std::uint16_t timeout = 0;
    std::uint8_t payload_bytes = 0;
};

struct ParsedNoticeLine {
    Notice notice;
    bool has_truncate_token = false;
    std::string truncate_token;
};

struct ParseError {
    std::uint64_t line = 0;
    std::string message;
};

class LineReader {
public:
    explicit LineReader(std::istream& input, std::size_t max_line_bytes = 1u << 20);
    bool next(std::string& line);
    std::uint64_t line_number() const { return line_number_; }
    std::string take_error() { return std::move(error_); }

private:
    std::istream& input_;
    std::size_t max_line_bytes_;
    std::uint64_t line_number_ = 0;
    std::string error_;
};

bool parse_batch_line(const std::string& line, ParsedBatchLine& out, std::string& error);
bool parse_notice_line(const std::string& line, std::uint64_t source_index,
                       ParsedNoticeLine& out, std::string& error);
bool parse_directory_header(const std::string& line, BatchHeader& out, std::string& error);

bool parse_u64(std::string_view text, std::uint64_t& value);
bool parse_u32(std::string_view text, std::uint32_t& value);
bool parse_u16(std::string_view text, std::uint16_t& value);
std::string trim(std::string_view text);
std::vector<std::string> split_ws(const std::string& line);

}  // namespace gsb

