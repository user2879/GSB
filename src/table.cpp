#include "bridge/table.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <set>
#include <sstream>
#include <unordered_set>

#include "bridge/error.hpp"
#include "bridge/text.hpp"

namespace bridge {
namespace {

bool equals_any(std::string_view value,
                std::initializer_list<std::string_view> choices) {
  for (const std::string_view choice : choices) {
    if (value == choice) {
      return true;
    }
  }
  return false;
}

bool starts_with_any(std::string_view value,
                     std::initializer_list<std::string_view> prefixes) {
  for (const std::string_view prefix : prefixes) {
    if (value.size() >= prefix.size() &&
        value.substr(0, prefix.size()) == prefix) {
      return true;
    }
  }
  return false;
}

bool is_batch_name(std::string_view normalized) {
  return equals_any(normalized, {"batch", "batch_id", "batch_index", "batchno",
                                  "batch_no", "group", "group_id", "批次",
                                  "批次号", "批次序号", "批号"}) ||
         starts_with_any(normalized, {"batch_", "group_"});
}

bool is_point_id_name(std::string_view normalized) {
  return equals_any(normalized, {"id", "index", "idx", "point", "point_id",
                                  "point_index", "point_no", "sample",
                                  "sample_id", "sample_index", "sequence",
                                  "sequence_id", "序号", "点位", "点位序号",
                                  "测点", "测点序号"}) ||
         starts_with_any(normalized, {"point_", "sample_"});
}

bool is_temperature_name(std::string_view normalized) {
  return equals_any(normalized, {"temp", "temperature", "temperature_c",
                                  "temp_c", "温度", "环境温度", "工况温度"}) ||
         starts_with_any(normalized, {"temperature", "temp_"});
}

bool is_traffic_name(std::string_view normalized) {
  return equals_any(normalized, {"traffic", "traffic_flow", "flow", "flow_rate",
                                  "vehicle_flow", "vehicles", "volume", "车流量",
                                  "流量", "交通量", "车辆数"}) ||
         starts_with_any(normalized, {"traffic", "flow"});
}

bool is_age_name(std::string_view normalized) {
  return equals_any(normalized, {"age", "structure_age", "bridge_age", "龄期",
                                  "结构龄期", "桥龄", "服役龄期"}) ||
         starts_with_any(normalized, {"structure_age", "bridge_age", "age_"});
}

bool is_expected_name(std::string_view normalized) {
  return equals_any(normalized, {"reference", "reference_coefficient",
                                  "reference_factor", "expected",
                                  "expected_coefficient", "expected_factor",
                                  "ground_truth", "groundtruth", "golden", "gold",
                                  "coefficient", "factor", "value", "ratio",
                                  "conversion_factor", "conversion_coefficient",
                                  "target", "系数", "基准系数",
                                  "参考系数", "高精度系数", "逐点系数", "换算系数",
                                  "可信系数"}) ||
         starts_with_any(normalized, {"reference_", "expected_", "golden_"});
}

bool is_missing_token(std::string_view token) {
  token = trim_view(token);
  if (token.empty()) {
    return true;
  }
  if (token.size() == 2 &&
      (token[0] == 'n' || token[0] == 'N') &&
      (token[1] == 'a' || token[1] == 'A')) {
    return true;
  }
  return token.size() == 4 &&
         (token[0] == 'n' || token[0] == 'N') &&
         (token[1] == 'u' || token[1] == 'U') &&
         (token[2] == 'l' || token[2] == 'L') &&
         (token[3] == 'l' || token[3] == 'L');
}

ColumnLayout header_layout(const std::vector<std::string_view>& fields,
                           char delimiter, TableRole role,
                           const std::string& source) {
  ColumnLayout layout;
  layout.delimiter = delimiter;
  layout.has_header = true;
  std::vector<std::string> unknown;
  for (std::size_t i = 0; i < fields.size(); ++i) {
    std::string normalized = normalize_name(fields[i]);
    if (!normalized.empty() && normalized.front() == '_') {
      normalized.erase(normalized.begin());
    }
    if (normalized.empty()) {
      continue;
    }
    if (is_batch_name(normalized) && layout.batch < 0) {
      layout.batch = static_cast<int>(i);
    } else if (is_point_id_name(normalized) && layout.point_id < 0) {
      layout.point_id = static_cast<int>(i);
    } else if (is_temperature_name(normalized) && layout.temperature < 0) {
      layout.temperature = static_cast<int>(i);
    } else if (is_traffic_name(normalized) && layout.traffic < 0) {
      layout.traffic = static_cast<int>(i);
    } else if (is_age_name(normalized) && layout.age < 0) {
      layout.age = static_cast<int>(i);
    } else if (is_expected_name(normalized) && layout.expected < 0) {
      layout.expected = static_cast<int>(i);
    } else {
      unknown.push_back(std::string(fields[i]));
    }
  }

  if (role == TableRole::Query) {
    if (layout.temperature < 0 || layout.traffic < 0 || layout.age < 0) {
      std::ostringstream message;
      message << "cannot identify temperature/traffic/age columns in " << source
              << " header";
      throw AppError(ErrorCode::Parse, message.str());
    }
  } else if (layout.expected < 0) {
    if (fields.size() == 1) {
      layout.expected = 0;
      layout.has_header = false;
    } else {
      std::ostringstream message;
      message << "cannot identify reference coefficient column in " << source
              << " header";
      throw AppError(ErrorCode::Parse, message.str());
    }
  }
  return layout;
}

ColumnLayout default_layout(std::size_t field_count, TableRole role,
                            char delimiter, const std::string& source) {
  ColumnLayout layout;
  layout.delimiter = delimiter;
  layout.has_header = false;
  if (role == TableRole::Query) {
    switch (field_count) {
      case 3:
        layout.temperature = 0;
        layout.traffic = 1;
        layout.age = 2;
        break;
      case 4:
        layout.point_id = 0;
        layout.temperature = 1;
        layout.traffic = 2;
        layout.age = 3;
        break;
      case 5:
        layout.batch = 0;
        layout.point_id = 1;
        layout.temperature = 2;
        layout.traffic = 3;
        layout.age = 4;
        break;
      case 6:
        layout.batch = 0;
        layout.point_id = 1;
        layout.temperature = 2;
        layout.traffic = 3;
        layout.age = 4;
        layout.expected = 5;
        break;
      default:
        throw AppError(ErrorCode::Parse,
                       "headerless query file " + source +
                           " must have 3, 4, 5, or 6 columns; found " +
                           std::to_string(field_count));
    }
  } else {
    switch (field_count) {
      case 1:
        layout.expected = 0;
        break;
      case 2:
        layout.point_id = 0;
        layout.expected = 1;
        break;
      case 3:
        layout.batch = 0;
        layout.point_id = 1;
        layout.expected = 2;
        break;
      case 5:
        layout.batch = 0;
        layout.point_id = 1;
        layout.temperature = 2;
        layout.traffic = 3;
        layout.age = 4;
        break;
      case 6:
        layout.batch = 0;
        layout.point_id = 1;
        layout.temperature = 2;
        layout.traffic = 3;
        layout.age = 4;
        layout.expected = 5;
        break;
      default:
        throw AppError(ErrorCode::Parse,
                       "headerless reference file " + source +
                           " must have 1, 2, 3, 5, or 6 columns; found " +
                           std::to_string(field_count));
    }
  }
  return layout;
}

bool looks_like_header(const std::vector<std::string_view>& fields) {
  for (const std::string_view field : fields) {
    const std::string normalized = normalize_name(field);
    if (is_batch_name(normalized) || is_point_id_name(normalized) ||
        is_temperature_name(normalized) || is_traffic_name(normalized) ||
        is_age_name(normalized) || is_expected_name(normalized)) {
      return true;
    }
  }
  return false;
}

std::string field_or_empty(const std::vector<std::string_view>& fields,
                           int index) {
  if (index < 0 || static_cast<std::size_t>(index) >= fields.size()) {
    return {};
  }
  return std::string(fields[static_cast<std::size_t>(index)]);
}

void validate_numeric_field(const std::vector<std::string_view>& fields,
                            int index, const char* name,
                            const std::string& source,
                            std::uint64_t line_number) {
  if (index < 0 || static_cast<std::size_t>(index) >= fields.size()) {
    throw AppError(ErrorCode::Parse,
                   source + ":" + std::to_string(line_number) +
                       " is missing column " + name);
  }
  double value = 0.0;
  if (!parse_double(fields[static_cast<std::size_t>(index)], value)) {
    throw AppError(ErrorCode::Parse,
                   source + ":" + std::to_string(line_number) +
                       " has a non-numeric " + name + " value");
  }
}

void scan_file(const std::string& path, TableRole role,
               std::vector<BatchLocation>& output, ColumnLayout& common_layout,
               bool& have_common_layout, std::uint64_t& total_points) {
  LineReader reader(path);
  std::string line;
  std::vector<std::string_view> fields;
  ColumnLayout layout;
  bool layout_ready = false;
  bool have_group = false;
  std::string current_group;
  std::uint64_t group_offset = 0;
  std::uint64_t group_count = 0;
  std::vector<BatchLocation::Checkpoint> group_checkpoints;
  std::uint64_t line_number = 0;
  std::uint64_t offset = 0;
  std::unordered_set<std::string> closed_groups;

  auto close_group = [&]() {
    if (!have_group) {
      return;
    }
    BatchLocation location;
    location.batch_id = current_group;
    location.path = path;
    location.offset = group_offset;
    location.point_count = group_count;
    location.ordinal = output.size();
    location.checkpoints = group_checkpoints;
    output.push_back(std::move(location));
    total_points += group_count;
    closed_groups.insert(current_group);
    have_group = false;
    group_count = 0;
    group_checkpoints.clear();
  };

  while (true) {
    offset = reader.byte_offset();
    if (!reader.next(line)) {
      break;
    }
    ++line_number;
    if (is_comment_or_blank(line)) {
      continue;
    }
    char delimiter = layout_ready ? layout.delimiter : detect_delimiter(line);
    split_fields(line, delimiter, fields);
    if (fields.empty()) {
      continue;
    }

    if (!layout_ready) {
      if (looks_like_header(fields)) {
        layout = header_layout(fields, delimiter, role, path);
      } else {
        layout = default_layout(fields.size(), role, delimiter, path);
      }
      layout_ready = true;
      if (layout.has_header) {
        if (!have_common_layout) {
          common_layout = layout;
          have_common_layout = true;
        } else if (common_layout.delimiter != layout.delimiter ||
                   common_layout.batch != layout.batch ||
                   common_layout.point_id != layout.point_id ||
                   common_layout.temperature != layout.temperature ||
                   common_layout.traffic != layout.traffic ||
                   common_layout.age != layout.age ||
                   common_layout.expected != layout.expected) {
          throw AppError(ErrorCode::Parse,
                         "inconsistent CSV headers across batch files near " +
                             path);
        }
        continue;
      }
    }
    if (role == TableRole::Reference && layout.expected < 0) {
      throw AppError(ErrorCode::Parse,
                     "reference file has no coefficient column: " + path);
    }

    if (role == TableRole::Query || layout.temperature >= 0) {
      validate_numeric_field(fields, layout.temperature, "temperature", path,
                             line_number);
    }
    if (role == TableRole::Query || layout.traffic >= 0) {
      validate_numeric_field(fields, layout.traffic, "traffic", path,
                             line_number);
    }
    if (role == TableRole::Query || layout.age >= 0) {
      validate_numeric_field(fields, layout.age, "age", path, line_number);
    }
    if (layout.point_id >= 0) {
      std::uint64_t id = 0;
      if (layout.point_id >= static_cast<int>(fields.size()) ||
          !parse_uint64(fields[static_cast<std::size_t>(layout.point_id)], id)) {
        throw AppError(ErrorCode::Parse,
                       path + ":" + std::to_string(line_number) +
                           " has an invalid point index");
      }
    }
    if (layout.expected >= 0) {
      double expected = 0.0;
      const std::string_view token =
          static_cast<std::size_t>(layout.expected) < fields.size()
              ? fields[static_cast<std::size_t>(layout.expected)]
              : std::string_view{};
      if (!is_missing_token(token) && !parse_double(token, expected)) {
        throw AppError(ErrorCode::Parse,
                       path + ":" + std::to_string(line_number) +
                           " has an invalid reference coefficient");
      }
    }

    std::string group = layout.batch >= 0 ? field_or_empty(fields, layout.batch)
                                           : file_stem(path);
    if (group.empty()) {
      throw AppError(ErrorCode::Parse,
                     path + ":" + std::to_string(line_number) +
                         " has an empty batch identifier");
    }
    if (!have_group || group != current_group) {
      close_group();
      if (closed_groups.find(group) != closed_groups.end()) {
        throw AppError(ErrorCode::Parse,
                       "batch " + group +
                           " is split into multiple non-contiguous groups in " +
                           path);
      }
      have_group = true;
      current_group = std::move(group);
      group_offset = offset;
      group_count = 0;
      group_checkpoints.push_back({0, offset});
    }
    if (group_count > 0 && group_count % 4096 == 0) {
      group_checkpoints.push_back({group_count, offset});
    }
    ++group_count;
  }
  close_group();
  if (!layout_ready) {
    throw AppError(ErrorCode::Parse, "no data rows found in " + path);
  }
  if (!have_common_layout && !output.empty()) {
    common_layout = layout;
    have_common_layout = true;
  }
}

bool is_table_extension(const std::filesystem::path& path) {
  std::string extension = lower_ascii(path.extension().string());
  return extension == ".csv" || extension == ".tsv" || extension == ".txt" ||
         extension == ".dat";
}

}  // namespace

TableSpec TableSpec::scan(const std::string& path, TableRole role) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::file_status status = fs::status(path, ec);
  if (ec || !fs::exists(status)) {
    throw AppError(ErrorCode::Io, "input path does not exist: " + path);
  }

  TableSpec result;
  result.source_ = path;
  result.role_ = role;
  std::vector<std::string> files;
  if (fs::is_directory(status)) {
    for (const auto& entry : fs::directory_iterator(path, ec)) {
      if (ec) {
        throw AppError(ErrorCode::Io, "cannot list directory: " + path);
      }
      if (!entry.is_regular_file()) {
        continue;
      }
      if (!is_table_extension(entry.path())) {
        continue;
      }
      files.push_back(entry.path().string());
    }
    std::sort(files.begin(), files.end());
  } else {
    files.push_back(path);
  }
  if (files.empty()) {
    throw AppError(ErrorCode::Io, "no CSV/TSV batch files found at: " + path);
  }

  bool have_common_layout = false;
  for (const std::string& file : files) {
    scan_file(file, role, result.batches_, result.layout_, have_common_layout,
              result.total_points_);
  }
  if (result.batches_.empty()) {
    throw AppError(ErrorCode::Parse, "no query/reference batches found at: " +
                                         path);
  }
  std::unordered_map<std::string, std::uint64_t> file_sizes;
  for (std::size_t i = 0; i < result.batches_.size(); ++i) {
    BatchLocation& location = result.batches_[i];
    std::uint64_t end = 0;
    for (std::size_t j = i + 1; j < result.batches_.size(); ++j) {
      if (result.batches_[j].path == location.path) {
        end = result.batches_[j].offset;
        break;
      }
    }
    if (end == 0) {
      auto it = file_sizes.find(location.path);
      if (it == file_sizes.end()) {
        std::error_code size_error;
        end = fs::file_size(location.path, size_error);
        if (size_error) {
          throw AppError(ErrorCode::Io,
                         "cannot stat input file: " + location.path);
        }
        it = file_sizes.emplace(location.path, end).first;
      } else {
        end = it->second;
      }
    }
    location.end_offset = std::max(end, location.offset);
  }
  return result;
}

std::vector<BatchLocation> split_location_by_counts(
    const BatchLocation& location, const std::vector<std::uint64_t>& counts) {
  std::vector<BatchLocation> result;
  if (counts.empty()) {
    return result;
  }
  std::uint64_t total = 0;
  std::vector<std::uint64_t> ends;
  ends.reserve(counts.size());
  for (const std::uint64_t count : counts) {
    total += count;
    ends.push_back(total);
  }
  if (total != location.point_count) {
    throw AppError(ErrorCode::Reference,
                   "cannot split a " + std::to_string(location.point_count) +
                       "-point reference range into " + std::to_string(total) +
                       " points");
  }

  LineReader reader(location.path);
  reader.seek(location.offset);
  std::string_view line;
  std::uint64_t seen = 0;
  std::size_t next_boundary = 0;
  std::vector<std::uint64_t> start_rows(counts.size(), 0);
  std::vector<std::uint64_t> start_offsets(counts.size(), location.offset);
  std::vector<BatchLocation::Checkpoint> checkpoints;
  checkpoints.push_back({0, location.offset});
  while (next_boundary < counts.size()) {
    const std::uint64_t offset = reader.byte_offset();
    if (!reader.next_view(line)) {
      break;
    }
    if (is_comment_or_blank(line)) {
      continue;
    }
    if (seen % 4096 == 0) {
      checkpoints.push_back({seen, offset});
    }
    ++seen;
    if (seen == ends[next_boundary]) {
      ++next_boundary;
      if (next_boundary < counts.size()) {
        start_rows[next_boundary] = seen;
        start_offsets[next_boundary] = reader.byte_offset();
      }
    }
  }
  if (seen != total || next_boundary != counts.size()) {
    throw AppError(ErrorCode::Reference,
                   "reference range ended before all query batches were mapped");
  }

  result.reserve(counts.size());
  for (std::size_t i = 0; i < counts.size(); ++i) {
    BatchLocation split = location;
    split.offset = start_offsets[i];
    split.end_offset = i + 1 < counts.size() ? start_offsets[i + 1]
                                              : location.end_offset;
    split.point_count = counts[i];
    split.ordinal = i;
    split.checkpoints.clear();
    split.checkpoints.push_back({0, split.offset});
    const std::uint64_t start_row = start_rows[i];
    const std::uint64_t end_row = start_row + counts[i];
    for (const auto& checkpoint : checkpoints) {
      if (checkpoint.row > start_row && checkpoint.row < end_row) {
        split.checkpoints.push_back(
            {checkpoint.row - start_row, checkpoint.offset});
      }
    }
    result.push_back(std::move(split));
  }
  return result;
}

TableCursor::TableCursor(const BatchLocation& location,
                         const ColumnLayout& layout, TableRole role) {
  reopen(location, layout, role);
}

void TableCursor::reopen(const BatchLocation& location,
                         const ColumnLayout& layout, TableRole role) {
  reader_.open(location.path);
  reader_.seek(location.offset);
  layout_ = &layout;
  role_ = role;
  location_ = location;
  limit_ = location.point_count;
  rows_read_ = 0;
  fields_.reserve(16);
}

bool TableCursor::parse_line(std::string_view line, TableRow& row,
                             std::string& error) {
  split_fields(line, layout_->delimiter, fields_);
  if (fields_.empty()) {
    error = "empty data line";
    return false;
  }
  if (layout_->batch >= 0) {
    const std::string_view batch =
        layout_->batch < static_cast<int>(fields_.size())
            ? fields_[static_cast<std::size_t>(layout_->batch)]
            : std::string_view{};
    if (batch != location_.batch_id) {
      error = "row batch identifier does not match planned batch " +
              location_.batch_id;
      return false;
    }
  }
  if (layout_->point_id >= 0) {
    if (layout_->point_id >= static_cast<int>(fields_.size()) ||
        !parse_uint64(fields_[static_cast<std::size_t>(layout_->point_id)],
                      row.point_id)) {
      error = "invalid point index";
      return false;
    }
  } else {
    row.point_id = rows_read_;
  }

  if (role_ == TableRole::Query) {
    if (!parse_double(fields_[static_cast<std::size_t>(layout_->temperature)],
                      row.temperature) ||
        !parse_double(fields_[static_cast<std::size_t>(layout_->traffic)],
                      row.traffic) ||
        !parse_double(fields_[static_cast<std::size_t>(layout_->age)],
                      row.age)) {
      error = "invalid temperature/traffic/age value";
      return false;
    }
  }

  row.has_expected = false;
  if (layout_->expected >= 0) {
    const std::string_view token =
        fields_[static_cast<std::size_t>(layout_->expected)];
    if (!is_missing_token(token)) {
      double expected = 0.0;
      if (!parse_double(token, expected)) {
        error = "invalid reference coefficient";
        return false;
      }
      row.expected = expected;
      row.has_expected = std::isfinite(expected);
    }
  }
  return true;
}

bool TableCursor::next(TableRow& row, std::string& error) {
  while (rows_read_ < limit_) {
    if (!reader_.next_view(line_)) {
      error = "unexpected end of batch file " + location_.path;
      return false;
    }
    if (is_comment_or_blank(line_)) {
      continue;
    }
    if (!parse_line(line_, row, error)) {
      error += " in " + location_.path;
      return false;
    }
    ++rows_read_;
    return true;
  }
  return false;
}

}  // namespace bridge
