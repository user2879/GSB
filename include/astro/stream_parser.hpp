#pragma once

#include "astro/rectifier.hpp"

#include <cstdint>
#include <string>

namespace astro {

// Feeds raw bytes from arbitrary push intervals. The parser keeps only the
// current incomplete line/block, so a cut inside a multibyte character,
// escape sequence or surrogate pair is reconstructed before semantic work.
class StreamParser {
public:
    explicit StreamParser(Rectifier& rectifier);

    void feed(const char* data, std::size_t size);
    void finish();

    std::uint64_t bytes_seen() const { return bytes_seen_; }
    std::uint64_t lines_seen() const { return lines_seen_; }

private:
    void handleLine(const std::string& line, std::uint64_t line_start,
                    std::uint64_t line_lf_offset);
    void startBlock(std::string_view header, std::uint64_t start_offset);
    void handleFieldLine(std::string_view line, std::uint64_t line_start);
    void completeBlock(std::uint64_t end_exclusive_offset);
    void abandonOpenBlock(std::uint64_t replacement_start_offset);

    Rectifier& rectifier_;
    std::string line_buffer_;
    std::uint64_t line_start_ = 0;
    std::uint64_t bytes_seen_ = 0;
    std::uint64_t lines_seen_ = 0;

    bool in_block_ = false;
    bool dead_block_ = false;
    std::uint64_t block_start_ = 0;
    Notice notice_;
};

}  // namespace astro
