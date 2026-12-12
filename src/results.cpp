#include "gsb/results.h"

#include <charconv>
#include <cstring>
#include <utility>

namespace gsb {

BufferedWriter::BufferedWriter(const std::string& path, std::size_t capacity)
    : output_(path, std::ios::binary | std::ios::trunc), buffer_(capacity), path_(path) {
    if (!output_) {
        good_ = false;
        error_ = "cannot open output file: " + path;
    }
}

BufferedWriter::~BufferedWriter() {
    if (good_) {
        try {
            flush();
        } catch (...) {
        }
    }
}

BufferedWriter& BufferedWriter::write(std::string_view text) {
    if (!good_) {
        return *this;
    }
    if (text.size() > buffer_.size()) {
        flush();
        output_.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!output_) {
            good_ = false;
            error_ = "write failed: " + path_;
        }
        return *this;
    }
    flush_if_needed(text.size());
    if (text.empty()) {
        return *this;
    }
    std::memcpy(buffer_.data() + used_, text.data(), text.size());
    used_ += text.size();
    return *this;
}

BufferedWriter& BufferedWriter::put(char value) {
    flush_if_needed(1);
    buffer_[used_++] = value;
    return *this;
}

void BufferedWriter::flush_if_needed(std::size_t incoming) {
    if (!good_) {
        return;
    }
    if (used_ + incoming > buffer_.size()) {
        flush();
    }
}

void BufferedWriter::flush() {
    if (!good_ || used_ == 0) {
        return;
    }
    output_.write(buffer_.data(), static_cast<std::streamsize>(used_));
    if (!output_) {
        good_ = false;
        error_ = "write failed: " + path_;
    }
    used_ = 0;
}

void BufferedWriter::close() {
    if (!good_) {
        return;
    }
    flush();
    output_.flush();
    if (!output_) {
        good_ = false;
        error_ = "flush failed: " + path_;
    }
}

std::string format_u64(std::uint64_t value) {
    char buffer[32];
    auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return std::string(buffer, result.ptr);
}

std::string format_u32(std::uint32_t value) {
    char buffer[16];
    auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return std::string(buffer, result.ptr);
}

}  // namespace gsb
