#pragma once

#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "gsb/kernel.h"

namespace gsb {

constexpr std::uint16_t kMaxChannels = 256;

struct ChannelCounts {
    std::uint64_t completed = 0;
    std::uint64_t aborted = 0;
    std::uint64_t not_started = 0;

    std::uint64_t total() const { return completed + aborted + not_started; }
};

struct BatchTotals {
    std::uint64_t instructions = 0;
    std::uint64_t min_tag = 0;
    std::uint64_t max_tag = 0;
    bool have_tag = false;
    std::uint64_t payload_bytes = 0;
    std::uint32_t max_payload_bytes = 0;
    std::array<ChannelCounts, kMaxChannels> channels{};
};

struct ResultDiskRecord {
    std::uint16_t channel = 0;
    std::uint8_t status = 0;
    std::uint8_t payload_bytes = 0;
    std::uint32_t truncate_pos = kNoTruncation;
    std::uint16_t timeout = 0;
    std::uint16_t reserved = 0;
};

static_assert(sizeof(ResultDiskRecord) == 12, "result record layout must stay compact");

class BufferedWriter {
public:
    explicit BufferedWriter(const std::string& path, std::size_t capacity = 4u << 20);
    ~BufferedWriter();
    BufferedWriter(const BufferedWriter&) = delete;
    BufferedWriter& operator=(const BufferedWriter&) = delete;

    BufferedWriter& write(std::string_view text);
    BufferedWriter& put(char value);
    void flush();
    void close();
    bool good() const { return good_; }
    const std::string& error() const { return error_; }

private:
    void flush_if_needed(std::size_t incoming);

    std::ofstream output_;
    std::vector<char> buffer_;
    std::size_t used_ = 0;
    bool good_ = true;
    std::string error_;
    std::string path_;
};

std::string format_u64(std::uint64_t value);
std::string format_u32(std::uint32_t value);

}  // namespace gsb

