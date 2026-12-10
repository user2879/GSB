#include "bridge/fast_io.hpp"

#include <cerrno>
#include <cstdlib>
#include <limits>
#include <system_error>
#include <vector>

namespace bridge {

OutputBuffer::OutputBuffer(const std::string& path, std::size_t capacity)
    : buffer_(capacity > 0 ? capacity : (1U << 20U)) {
  file_ = std::fopen(path.c_str(), "wb");
  if (file_ == nullptr) {
    throw AppError(ErrorCode::Io, "cannot open output file: " + path +
                                      ": " + std::strerror(errno));
  }
  std::setvbuf(file_, nullptr, _IONBF, 0);
}

OutputBuffer::~OutputBuffer() {
  if (file_ != nullptr) {
    std::fclose(file_);
  }
}

void OutputBuffer::reserve(std::size_t size) {
  if (used_ + size <= buffer_.size()) {
    return;
  }
  flush();
  if (size > buffer_.size()) {
    buffer_.resize(size);
  }
}

void OutputBuffer::put(const char* data, std::size_t size) {
  reserve(size);
  std::memcpy(buffer_.data() + used_, data, size);
  used_ += size;
}

void OutputBuffer::put_char(char c) {
  reserve(1);
  buffer_[used_++] = c;
}

void OutputBuffer::put_uint(std::uint64_t value) {
  reserve(32);
  const auto result = std::to_chars(buffer_.data() + used_,
                                    buffer_.data() + buffer_.size(), value);
  used_ = static_cast<std::size_t>(result.ptr - buffer_.data());
}

void OutputBuffer::put_double(double value, int precision) {
  if (!std::isfinite(value)) {
    return;
  }
  reserve(64);
  const int digits = precision > 0 ? precision : 17;
  auto result = std::to_chars(buffer_.data() + used_,
                              buffer_.data() + buffer_.size(), value,
                              std::chars_format::general, digits);
  if (result.ec != std::errc{}) {
    const int written = std::snprintf(buffer_.data() + used_,
                                      buffer_.size() - used_, "%.17g", value);
    if (written < 0) {
      return;
    }
    used_ += static_cast<std::size_t>(written);
    return;
  }
  used_ = static_cast<std::size_t>(result.ptr - buffer_.data());
}

void OutputBuffer::put_csv_string(std::string_view value) {
  bool quote = false;
  for (const char c : value) {
    if (c == ',' || c == '"' || c == '\n' || c == '\r') {
      quote = true;
      break;
    }
  }
  if (!quote) {
    put(value);
    return;
  }
  put_char('"');
  for (const char c : value) {
    if (c == '"') {
      put_char('"');
    }
    put_char(c);
  }
  put_char('"');
}

void OutputBuffer::flush() {
  if (used_ == 0 || file_ == nullptr) {
    return;
  }
  const std::size_t written = std::fwrite(buffer_.data(), 1, used_, file_);
  if (written != used_) {
    throw AppError(ErrorCode::Io, "short write to output file");
  }
  used_ = 0;
  if (std::fflush(file_) != 0) {
    throw AppError(ErrorCode::Io, "cannot flush output file");
  }
}

LineReader::LineReader(const std::string& path) { open(path); }

void LineReader::open(const std::string& path) {
  close();
  path_ = path;
  file_ = std::fopen(path.c_str(), "rb");
  if (file_ == nullptr) {
    throw AppError(ErrorCode::Io, "cannot open input file: " + path + ": " +
                                      std::strerror(errno));
  }
}

LineReader::~LineReader() { close(); }

LineReader::LineReader(LineReader&& other) noexcept
    : file_(other.file_),
      path_(std::move(other.path_)),
      line_(other.line_),
      capacity_(other.capacity_) {
  other.file_ = nullptr;
  other.line_ = nullptr;
  other.capacity_ = 0;
}

LineReader& LineReader::operator=(LineReader&& other) noexcept {
  if (this != &other) {
    close();
    file_ = other.file_;
    path_ = std::move(other.path_);
    line_ = other.line_;
    capacity_ = other.capacity_;
    other.file_ = nullptr;
    other.line_ = nullptr;
    other.capacity_ = 0;
  }
  return *this;
}

void LineReader::close() {
  if (file_ != nullptr) {
    std::fclose(file_);
    file_ = nullptr;
  }
  std::free(line_);
  line_ = nullptr;
  capacity_ = 0;
}

bool LineReader::next(std::string& line) {
  std::string_view view;
  if (!next_view(view)) {
    return false;
  }
  line.assign(view.data(), view.size());
  return true;
}

bool LineReader::next_view(std::string_view& line) {
  const ssize_t size = ::getline(&line_, &capacity_, file_);
  if (size < 0) {
    return false;
  }
  line = std::string_view(line_, static_cast<std::size_t>(size));
  return true;
}

std::uint64_t LineReader::byte_offset() const noexcept {
  const off_t offset = ::ftello(file_);
  return offset < 0 ? 0 : static_cast<std::uint64_t>(offset);
}

void LineReader::seek(std::uint64_t offset) {
  if (::fseeko(file_, static_cast<off_t>(offset), SEEK_SET) != 0) {
    throw AppError(ErrorCode::Io, "cannot seek input file: " + path_);
  }
  std::clearerr(file_);
}

}  // namespace bridge
