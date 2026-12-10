#include "bridge/batch_loader.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <limits>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "bridge/error.hpp"
#include "bridge/text.hpp"

namespace bridge {
namespace {

constexpr std::uint64_t kMissingPointId =
    std::numeric_limits<std::uint64_t>::max();

class MappedRange {
 public:
  MappedRange(const std::string& path, std::uint64_t offset,
              std::uint64_t end_offset) {
    if (end_offset < offset) {
      throw AppError(ErrorCode::Io, "invalid mapped range for " + path);
    }
    const long page_size = ::sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
      throw AppError(ErrorCode::Io, "cannot determine page size");
    }
    const std::uint64_t page = static_cast<std::uint64_t>(page_size);
    const std::uint64_t aligned = offset & ~(page - 1U);
    delta_ = static_cast<std::size_t>(offset - aligned);
    const std::uint64_t map_length = (end_offset - aligned);
    if (map_length == 0) {
      throw AppError(ErrorCode::Io, "empty mapped range for " + path);
    }
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      throw AppError(ErrorCode::Io, "cannot open input file: " + path + ": " +
                                        std::strerror(errno));
    }
    base_ = static_cast<const char*>(
        ::mmap(nullptr, static_cast<std::size_t>(map_length), PROT_READ,
               MAP_PRIVATE, fd, static_cast<off_t>(aligned)));
    ::close(fd);
    if (base_ == MAP_FAILED) {
      base_ = nullptr;
      throw AppError(ErrorCode::Io, "cannot mmap input file: " + path + ": " +
                                        std::strerror(errno));
    }
    length_ = static_cast<std::size_t>(map_length);
    ::madvise(static_cast<void*>(const_cast<char*>(base_)), length_,
              MADV_SEQUENTIAL);
    begin_ = base_ + delta_;
    end_ = begin_ + static_cast<std::size_t>(end_offset - offset);
  }

  ~MappedRange() {
    if (base_ != nullptr) {
      ::munmap(static_cast<void*>(const_cast<char*>(base_)), length_);
    }
  }

  MappedRange(const MappedRange&) = delete;
  MappedRange& operator=(const MappedRange&) = delete;

  const char* begin() const noexcept { return begin_; }
  const char* end() const noexcept { return end_; }

 private:
  const char* base_ = nullptr;
  const char* begin_ = nullptr;
  const char* end_ = nullptr;
  std::size_t length_ = 0;
  std::size_t delta_ = 0;
};

struct Segment {
  std::uint64_t start_row = 0;
  std::uint64_t count = 0;
  const char* begin = nullptr;
  const char* end = nullptr;
};

bool missing_value(std::string_view token) {
  token = trim_view(token);
  if (token.empty()) {
    return true;
  }
  if (token.size() == 2 && (token[0] == 'n' || token[0] == 'N') &&
      (token[1] == 'a' || token[1] == 'A')) {
    return true;
  }
  return token.size() == 4 && (token[0] == 'n' || token[0] == 'N') &&
         (token[1] == 'u' || token[1] == 'U') &&
         (token[2] == 'l' || token[2] == 'L') &&
         (token[3] == 'l' || token[3] == 'L');
}

void split_fields_fast(std::string_view line, char delimiter,
                       std::vector<std::string_view>& fields) {
  if (delimiter == ' ' || std::memchr(line.data(), '"', line.size()) != nullptr) {
    split_fields(line, delimiter, fields);
    return;
  }
  fields.clear();
  const char* cursor = line.data();
  const char* end = cursor + line.size();
  while (cursor <= end) {
    const void* match = std::memchr(cursor, delimiter,
                                    static_cast<std::size_t>(end - cursor));
    const char* field_end = match == nullptr
                                ? end
                                : static_cast<const char*>(match);
    fields.push_back(trim_view(std::string_view(
        cursor, static_cast<std::size_t>(field_end - cursor))));
    if (match == nullptr) {
      break;
    }
    cursor = field_end + 1;
  }
}

bool parse_double_fast(std::string_view token, double& value) {
  const char* first = token.data();
  const char* last = first + token.size();
  const auto result = std::from_chars(first, last, value);
  if (result.ec == std::errc{} && result.ptr == last) {
    return true;
  }
  return parse_double(token, value);
}

std::vector<Segment> make_segments(const BatchLocation& location,
                                   const ColumnLayout& layout,
                                   const MappedRange& range,
                                   std::size_t worker_threads) {
  const std::size_t available = std::max<std::size_t>(1, location.checkpoints.size());
  const std::size_t count = std::max<std::size_t>(
      1, std::min(worker_threads, available));
  std::vector<std::size_t> boundary_indices(count + 1, 0);
  for (std::size_t i = 0; i <= count; ++i) {
    boundary_indices[i] =
        std::min(available, (i * available) / count);
  }
  std::vector<Segment> segments;
  segments.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t start_index = boundary_indices[i];
    const std::size_t end_index = boundary_indices[i + 1];
    if (start_index >= available) {
      continue;
    }
    const BatchLocation::Checkpoint& start = location.checkpoints[start_index];
    Segment segment;
    segment.start_row = start.row;
    segment.begin = range.begin() + static_cast<std::ptrdiff_t>(
                                       start.offset - location.offset);
    if (end_index < available) {
      const BatchLocation::Checkpoint& end = location.checkpoints[end_index];
      segment.count = end.row - start.row;
      segment.end = range.begin() + static_cast<std::ptrdiff_t>(
                                      end.offset - location.offset);
    } else {
      segment.count = location.point_count - start.row;
      segment.end = range.end();
    }
    if (segment.count > 0 && segment.begin <= segment.end) {
      segments.push_back(segment);
    }
  }
  if (segments.empty()) {
    Segment segment;
    segment.start_row = 0;
    segment.count = location.point_count;
    segment.begin = range.begin();
    segment.end = range.end();
    segments.push_back(segment);
  }
  (void)layout;
  return segments;
}

template <typename Function>
void run_parallel(std::vector<Segment>& segments, std::size_t worker_threads,
                  const std::string& path, Function function) {
  if (segments.size() <= 1 || worker_threads <= 1) {
    for (std::size_t i = 0; i < segments.size(); ++i) {
      function(i);
    }
    return;
  }
  std::vector<std::exception_ptr> errors(segments.size());
  std::vector<std::thread> threads;
  threads.reserve(segments.size());
  for (std::size_t i = 0; i < segments.size(); ++i) {
    threads.emplace_back([&, i]() {
      try {
        function(i);
      } catch (...) {
        errors[i] = std::current_exception();
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  for (std::size_t i = 0; i < errors.size(); ++i) {
    if (errors[i]) {
      try {
        std::rethrow_exception(errors[i]);
      } catch (const AppError& error) {
        throw AppError(error.code(), path + ": " + error.what());
      }
    }
  }
}

void parse_query_segment(const Segment& segment, const ColumnLayout& layout,
                         const BatchLocation& location,
                         std::vector<ParsedQueryPoint>& output,
                         std::vector<std::string_view>& fields) {
  const char* cursor = segment.begin;
  std::uint64_t row = 0;
  while (cursor < segment.end) {
    const void* newline = std::memchr(cursor, '\n',
                                      static_cast<std::size_t>(segment.end - cursor));
    const char* line_end = newline == nullptr
                               ? segment.end
                               : static_cast<const char*>(newline);
    const std::string_view line(
        cursor, static_cast<std::size_t>(line_end - cursor));
    cursor = newline == nullptr ? segment.end : line_end + 1;
    if (is_comment_or_blank(line)) {
      continue;
    }
    if (row >= segment.count) {
      throw AppError(ErrorCode::Parse,
                     "more data rows than expected in batch range");
    }
    split_fields_fast(line, layout.delimiter, fields);
    const std::size_t required = static_cast<std::size_t>(
        std::max({layout.temperature, layout.traffic, layout.age,
                  layout.point_id, layout.batch, layout.expected})) + 1U;
    if (fields.size() < required) {
      throw AppError(ErrorCode::Parse, "short query row");
    }
    if (layout.batch >= 0 &&
        fields[static_cast<std::size_t>(layout.batch)] != location.batch_id) {
      throw AppError(ErrorCode::Parse,
                     "row batch identifier does not match planned batch " +
                         location.batch_id);
    }
    ParsedQueryPoint point;
    point.point_id = kMissingPointId;
    if (layout.point_id >= 0 &&
        !parse_uint64(fields[static_cast<std::size_t>(layout.point_id)],
                      point.point_id)) {
      throw AppError(ErrorCode::Parse, "invalid query point index");
    }
    if (!parse_double_fast(
            fields[static_cast<std::size_t>(layout.temperature)],
            point.temperature) ||
        !parse_double_fast(
            fields[static_cast<std::size_t>(layout.traffic)],
            point.traffic) ||
        !parse_double_fast(fields[static_cast<std::size_t>(layout.age)],
                           point.age)) {
      throw AppError(ErrorCode::Parse,
                     "invalid temperature/traffic/age value");
    }
    point.expected = std::numeric_limits<double>::quiet_NaN();
    if (layout.expected >= 0) {
      const std::string_view token =
          fields[static_cast<std::size_t>(layout.expected)];
      if (!missing_value(token)) {
        double expected = 0.0;
        if (!parse_double_fast(token, expected)) {
          throw AppError(ErrorCode::Parse, "invalid reference coefficient");
        }
        point.expected = expected;
      }
    }
    output[static_cast<std::size_t>(segment.start_row + row)] = point;
    ++row;
  }
  if (row != segment.count) {
    throw AppError(ErrorCode::Parse,
                   "fewer data rows than expected in batch range");
  }
}

void parse_reference_segment(const Segment& segment, const ColumnLayout& layout,
                             const BatchLocation& location,
                             std::vector<ParsedReferencePoint>& output,
                             std::vector<std::string_view>& fields) {
  if (layout.expected < 0) {
    throw AppError(ErrorCode::Reference,
                   "reference layout has no coefficient column");
  }
  const char* cursor = segment.begin;
  std::uint64_t row = 0;
  while (cursor < segment.end) {
    const void* newline = std::memchr(cursor, '\n',
                                      static_cast<std::size_t>(segment.end - cursor));
    const char* line_end = newline == nullptr
                               ? segment.end
                               : static_cast<const char*>(newline);
    const std::string_view line(
        cursor, static_cast<std::size_t>(line_end - cursor));
    cursor = newline == nullptr ? segment.end : line_end + 1;
    if (is_comment_or_blank(line)) {
      continue;
    }
    if (row >= segment.count) {
      throw AppError(ErrorCode::Reference,
                     "more reference rows than expected in batch range");
    }
    split_fields_fast(line, layout.delimiter, fields);
    const std::size_t required = static_cast<std::size_t>(
        std::max({layout.point_id, layout.batch, layout.expected})) + 1U;
    if (fields.size() < required) {
      throw AppError(ErrorCode::Parse, "short reference row");
    }
    if (layout.batch >= 0 &&
        fields[static_cast<std::size_t>(layout.batch)] != location.batch_id) {
      throw AppError(ErrorCode::Reference,
                     "reference batch identifier does not match planned batch");
    }
    ParsedReferencePoint point;
    point.point_id = kMissingPointId;
    if (layout.point_id >= 0 &&
        !parse_uint64(fields[static_cast<std::size_t>(layout.point_id)],
                      point.point_id)) {
      throw AppError(ErrorCode::Parse, "invalid reference point index");
    }
    const std::string_view token =
        fields[static_cast<std::size_t>(layout.expected)];
    point.expected = std::numeric_limits<double>::quiet_NaN();
    if (!missing_value(token)) {
      double expected = 0.0;
      if (!parse_double_fast(token, expected)) {
        throw AppError(ErrorCode::Parse, "invalid reference coefficient");
      }
      point.expected = expected;
    }
    output[static_cast<std::size_t>(segment.start_row + row)] = point;
    ++row;
  }
  if (row != segment.count) {
    throw AppError(ErrorCode::Reference,
                   "fewer reference rows than expected in batch range");
  }
}

}  // namespace

std::vector<ParsedQueryPoint> load_query_batch(
    const BatchLocation& location, const ColumnLayout& layout,
    std::size_t worker_threads) {
  std::vector<ParsedQueryPoint> output;
  load_query_batch_into(location, layout, worker_threads, output);
  return output;
}

void load_query_batch_into(const BatchLocation& location,
                           const ColumnLayout& layout,
                           std::size_t worker_threads,
                           std::vector<ParsedQueryPoint>& output) {
  if (location.point_count == 0) {
    output.clear();
    return;
  }
  MappedRange range(location.path, location.offset, location.end_offset);
  std::vector<Segment> segments = make_segments(location, layout, range,
                                                worker_threads);
  output.resize(static_cast<std::size_t>(location.point_count));
  run_parallel(segments, worker_threads, location.path,
               [&](std::size_t index) {
                 std::vector<std::string_view> fields;
                 fields.reserve(16);
                 parse_query_segment(segments[index], layout, location, output,
                                     fields);
               });
  for (std::uint64_t i = 0; i < location.point_count; ++i) {
    if (output[static_cast<std::size_t>(i)].point_id == kMissingPointId) {
      output[static_cast<std::size_t>(i)].point_id = i;
    }
  }
}

std::vector<ParsedReferencePoint> load_reference_batch(
    const BatchLocation& location, const ColumnLayout& layout,
    std::size_t worker_threads) {
  std::vector<ParsedReferencePoint> output;
  load_reference_batch_into(location, layout, worker_threads, output);
  return output;
}

void load_reference_batch_into(const BatchLocation& location,
                               const ColumnLayout& layout,
                               std::size_t worker_threads,
                               std::vector<ParsedReferencePoint>& output) {
  if (location.point_count == 0) {
    output.clear();
    return;
  }
  MappedRange range(location.path, location.offset, location.end_offset);
  std::vector<Segment> segments = make_segments(location, layout, range,
                                                worker_threads);
  output.resize(static_cast<std::size_t>(location.point_count));
  run_parallel(segments, worker_threads, location.path,
               [&](std::size_t index) {
                 std::vector<std::string_view> fields;
                 fields.reserve(8);
                 parse_reference_segment(segments[index], layout, location,
                                         output, fields);
               });
  for (std::uint64_t i = 0; i < location.point_count; ++i) {
    if (output[static_cast<std::size_t>(i)].point_id == kMissingPointId) {
      output[static_cast<std::size_t>(i)].point_id = i;
    }
  }
}

}  // namespace bridge
