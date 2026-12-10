#pragma once

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "bridge/error.hpp"

namespace bridge {

class OutputBuffer {
 public:
  explicit OutputBuffer(const std::string& path,
                        std::size_t capacity = 1U << 20U);
  ~OutputBuffer();

  OutputBuffer(const OutputBuffer&) = delete;
  OutputBuffer& operator=(const OutputBuffer&) = delete;

  void put(const char* data, std::size_t size);
  void put(std::string_view text) { put(text.data(), text.size()); }
  void put_char(char c);
  void put_uint(std::uint64_t value);
  void put_double(double value, int precision = 17);
  void put_csv_string(std::string_view value);
  void flush();

 private:
  void reserve(std::size_t size);

  std::FILE* file_ = nullptr;
  std::vector<char> buffer_;
  std::size_t used_ = 0;
};

class LineReader {
 public:
  LineReader() = default;
  explicit LineReader(const std::string& path);
  ~LineReader();

  LineReader(const LineReader&) = delete;
  LineReader& operator=(const LineReader&) = delete;
  LineReader(LineReader&& other) noexcept;
  LineReader& operator=(LineReader&& other) noexcept;

  bool next(std::string& line);
  bool next_view(std::string_view& line);
  std::uint64_t byte_offset() const noexcept;
  void seek(std::uint64_t offset);
  void open(const std::string& path);
  const std::string& path() const noexcept { return path_; }

 private:
  void close();

  std::FILE* file_ = nullptr;
  std::string path_;
  char* line_ = nullptr;
  std::size_t capacity_ = 0;
};

}  // namespace bridge
