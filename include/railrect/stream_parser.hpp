#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include "railrect/types.hpp"

namespace railrect {

class StreamParser {
 public:
  using CommandCallback = std::function<void(CommandRecord)>;

  explicit StreamParser(CommandCallback callback);

  // The kernel accepts only byte blocks. Blocks may be one byte, 16 bytes,
  // 4 KiB, 256 KiB, or any other cut; parsing state is carried across calls.
  void feed(const std::uint8_t* data, std::size_t size);
  void finish();

  std::uint64_t bytes_seen() const { return bytes_seen_; }

  struct Token {
    std::string text;
    std::size_t start = 0;
  };

 private:
  void processLine(const std::string& line, std::uint64_t line_start,
                   std::uint64_t line_end, bool final_line);
  std::vector<Token> splitPipeTokens(const std::string& line) const;
  void startCommand(const std::vector<Token>& tokens, std::uint64_t line_start);
  void handleEndMarker(const std::vector<Token>& tokens, std::uint64_t line_start,
                       std::uint64_t line_end);
  void handleSection(const std::vector<Token>& tokens, std::uint64_t line_start);
  void handleBlock(const std::vector<Token>& tokens, std::uint64_t line_start);
  void handleEvent(const std::vector<Token>& tokens, std::uint64_t line_start);
  void emitCurrent();
  void resetCurrent();
  void markParseError(const std::string& category, const std::string& message,
                      std::uint64_t offset, std::uint64_t line_start);

  CommandCallback callback_;
  std::string pending_line_;
  std::size_t newline_search_hint_ = 0;
  std::uint64_t line_start_offset_ = 0;
  std::uint64_t bytes_seen_ = 0;
  std::uint64_t next_sequence_ = 1;
  bool in_command_ = false;
  CommandRecord current_;
};

}  // namespace railrect
