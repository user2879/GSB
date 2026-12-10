#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "bridge/fast_io.hpp"

namespace bridge {

enum class TableRole { Query, Reference };

struct ColumnLayout {
  int batch = -1;
  int point_id = -1;
  int temperature = -1;
  int traffic = -1;
  int age = -1;
  int expected = -1;
  char delimiter = ',';
  bool has_header = false;
};

struct BatchLocation {
  std::string batch_id;
  std::string path;
  std::uint64_t offset = 0;
  std::uint64_t end_offset = 0;
  std::uint64_t point_count = 0;
  std::uint64_t ordinal = 0;
  struct Checkpoint {
    std::uint64_t row = 0;
    std::uint64_t offset = 0;
  };
  // Checkpoints at row 0 and then every 4096 rows within this batch range.
  std::vector<Checkpoint> checkpoints;
};

struct TableRow {
  std::uint64_t point_id = 0;
  double temperature = 0.0;
  double traffic = 0.0;
  double age = 0.0;
  bool has_expected = false;
  double expected = 0.0;
};

class TableSpec {
 public:
  static TableSpec scan(const std::string& path, TableRole role);

  const std::vector<BatchLocation>& batches() const noexcept { return batches_; }
  const ColumnLayout& layout() const noexcept { return layout_; }
  std::uint64_t total_points() const noexcept { return total_points_; }
  std::size_t batch_count() const noexcept { return batches_.size(); }
  const std::string& source() const noexcept { return source_; }

  bool has_batch_column() const noexcept { return layout_.batch >= 0; }
  bool has_expected_column() const noexcept { return layout_.expected >= 0; }

 private:
  std::string source_;
  TableRole role_ = TableRole::Query;
  ColumnLayout layout_;
  std::vector<BatchLocation> batches_;
  std::uint64_t total_points_ = 0;
};

std::vector<BatchLocation> split_location_by_counts(
    const BatchLocation& location, const std::vector<std::uint64_t>& counts);

class TableCursor {
 public:
  TableCursor(const BatchLocation& location, const ColumnLayout& layout,
              TableRole role);

  bool next(TableRow& row, std::string& error);
  std::uint64_t rows_read() const noexcept { return rows_read_; }
  void reopen(const BatchLocation& location, const ColumnLayout& layout,
              TableRole role);

 private:
  bool parse_line(std::string_view line, TableRow& row, std::string& error);

  LineReader reader_;
  const ColumnLayout* layout_ = nullptr;
  TableRole role_ = TableRole::Query;
  BatchLocation location_;
  std::uint64_t limit_ = 0;
  std::uint64_t rows_read_ = 0;
  std::vector<std::string_view> fields_;
  std::string_view line_;
};

}  // namespace bridge
