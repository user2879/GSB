#include "contour_core.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string_view>
#include <system_error>
#include <unordered_map>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace contour {
namespace {

bool parse_u32(const std::string& text, std::uint32_t& value) {
  if (text.empty()) return false;
  std::uint64_t parsed = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  auto result = std::from_chars(begin, end, parsed);
  if (result.ec != std::errc() || result.ptr != end) return false;
  if (parsed > std::numeric_limits<std::uint32_t>::max()) return false;
  value = static_cast<std::uint32_t>(parsed);
  return true;
}

bool parse_float(const std::string& text, float& value) {
  if (text.empty()) return false;
  if (text == "nan" || text == "NaN" || text == "NAN") {
    value = std::numeric_limits<float>::quiet_NaN();
    return true;
  }
  char* end = nullptr;
  errno = 0;
  value = std::strtof(text.c_str(), &end);
  return errno == 0 && end != text.c_str() && *end == '\0';
}

bool checked_size(std::uint64_t count, std::uint64_t element_size,
                  std::uint64_t& result) {
  if (element_size != 0 &&
      count > std::numeric_limits<std::uint64_t>::max() / element_size) {
    return false;
  }
  result = count * element_size;
  return true;
}

std::string join_path(const std::string& base, const std::string& path) {
  if (path.empty()) return base;
  std::filesystem::path candidate(path);
  if (candidate.is_absolute()) return candidate.lexically_normal().string();
  return (std::filesystem::path(base) / candidate).lexically_normal().string();
}

bool file_size(const std::string& path, std::uint64_t& size, std::string& error) {
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0) {
    error = "cannot stat " + path + ": " + std::strerror(errno);
    return false;
  }
  if (!S_ISREG(st.st_mode)) {
    error = "not a regular file: " + path;
    return false;
  }
  size = static_cast<std::uint64_t>(st.st_size);
  return true;
}

bool require_file_size(const std::string& path, std::uint64_t expected,
                       std::string& error) {
  std::uint64_t actual = 0;
  if (!file_size(path, actual, error)) return false;
  if (actual != expected) {
    std::ostringstream out;
    out << "wrong size for " << path << ": expected " << expected
        << " bytes, got " << actual;
    error = out.str();
    return false;
  }
  return true;
}

bool read_file_bytes(const std::string& path, void* destination,
                     std::size_t bytes, std::string& error) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    error = "cannot open " + path + ": " + std::strerror(errno);
    return false;
  }
  std::size_t done = 0;
  auto* output = static_cast<std::uint8_t*>(destination);
  while (done < bytes) {
    const ssize_t count = ::read(fd, output + done, bytes - done);
    if (count < 0) {
      if (errno == EINTR) continue;
      error = "cannot read " + path + ": " + std::strerror(errno);
      ::close(fd);
      return false;
    }
    if (count == 0) {
      error = "short read from " + path;
      ::close(fd);
      return false;
    }
    done += static_cast<std::size_t>(count);
  }
  ::close(fd);
  return true;
}

template <typename T>
bool read_vector_file(const std::string& path, std::vector<T>& values,
                      std::string& error) {
  std::uint64_t bytes = 0;
  if (!file_size(path, bytes, error)) return false;
  if (bytes % sizeof(T) != 0) {
    error = "file size is not a multiple of element size: " + path;
    return false;
  }
  values.resize(static_cast<std::size_t>(bytes / sizeof(T)));
  if (values.empty()) return true;
  return read_file_bytes(path, values.data(), static_cast<std::size_t>(bytes),
                         error);
}

struct TileDef {
  std::uint32_t row0 = 0;
  std::uint32_t col0 = 0;
  std::uint32_t rows = 0;
  std::uint32_t cols = 0;
  std::string path;
};

bool load_manifest_text(const std::string& path,
                        std::unordered_map<std::string, std::string>& values,
                        std::vector<TileDef>& tiles, std::string& error) {
  std::ifstream input(path);
  if (!input) {
    error = "cannot open manifest: " + path;
    return false;
  }
  std::string line;
  bool saw_magic = false;
  std::size_t line_number = 0;
  while (std::getline(input, line)) {
    ++line_number;
    const std::size_t comment = line.find('#');
    if (comment != std::string::npos) line.resize(comment);
    std::istringstream row(line);
    std::vector<std::string> tokens;
    std::string token;
    while (row >> token) tokens.push_back(token);
    if (tokens.empty()) continue;
    if (!saw_magic) {
      if (tokens.size() != 2 || tokens[0] != "CONTOUR_BATCH" ||
          tokens[1] != "1") {
        error = "manifest must start with CONTOUR_BATCH 1";
        return false;
      }
      saw_magic = true;
      continue;
    }
    if (tokens[0] == "tile") {
      if (tokens.size() != 6) {
        error = "invalid tile line " + std::to_string(line_number);
        return false;
      }
      TileDef tile;
      if (!parse_u32(tokens[1], tile.row0) ||
          !parse_u32(tokens[2], tile.col0) ||
          !parse_u32(tokens[3], tile.rows) ||
          !parse_u32(tokens[4], tile.cols)) {
        error = "invalid tile numeric field on line " +
                std::to_string(line_number);
        return false;
      }
      tile.path = tokens[5];
      tiles.push_back(std::move(tile));
      continue;
    }
    if (tokens.size() != 2) {
      error = "invalid manifest line " + std::to_string(line_number) +
              ": expected key value";
      return false;
    }
    values[tokens[0]] = tokens[1];
  }
  if (!saw_magic) {
    error = "empty or invalid manifest";
    return false;
  }
  return true;
}

bool get_required(const std::unordered_map<std::string, std::string>& values,
                  const std::string& key, std::string& result,
                  std::string& error) {
  auto it = values.find(key);
  if (it == values.end() || it->second.empty()) {
    error = "missing manifest key: " + key;
    return false;
  }
  result = it->second;
  return true;
}

bool validate_row_major_cells(const std::string& rows_path,
                              const std::string& cols_path,
                              std::uint32_t cell_rows,
                              std::uint32_t cell_cols, std::string& error) {
  const std::uint64_t count =
      static_cast<std::uint64_t>(cell_rows) * cell_cols;
  std::uint64_t bytes = 0;
  if (!checked_size(count, sizeof(std::int32_t), bytes)) {
    error = "cell table size overflow";
    return false;
  }
  if (!require_file_size(rows_path, bytes, error) ||
      !require_file_size(cols_path, bytes, error)) {
    return false;
  }
  MappedFile rows_map;
  MappedFile cols_map;
  if (!rows_map.open(rows_path, error) || !cols_map.open(cols_path, error)) {
    return false;
  }
  const auto* rows = static_cast<const std::int32_t*>(rows_map.data());
  const auto* cols = static_cast<const std::int32_t*>(cols_map.data());
  for (std::uint64_t index = 0; index < count; ++index) {
    const std::uint32_t expected_row =
        static_cast<std::uint32_t>(index / cell_cols);
    const std::uint32_t expected_col =
        static_cast<std::uint32_t>(index % cell_cols);
    if (rows[index] != static_cast<std::int32_t>(expected_row) ||
        cols[index] != static_cast<std::int32_t>(expected_col)) {
      error = "row-major cell row/column table is not canonical at index " +
              std::to_string(index);
      return false;
    }
  }
  return true;
}

bool build_explicit_cell_table(const std::string& rows_path,
                               const std::string& cols_path,
                               const std::string& ids_path,
                               std::uint32_t cell_rows,
                               std::uint32_t cell_cols,
                               std::vector<std::uint64_t>& ids,
                               std::string& error) {
  const std::uint64_t count =
      static_cast<std::uint64_t>(cell_rows) * cell_cols;
  std::uint64_t row_bytes = 0;
  std::uint64_t id_bytes = 0;
  if (!checked_size(count, sizeof(std::int32_t), row_bytes) ||
      !checked_size(count, sizeof(std::uint64_t), id_bytes)) {
    error = "cell table size overflow";
    return false;
  }
  if (!require_file_size(rows_path, row_bytes, error) ||
      !require_file_size(cols_path, row_bytes, error) ||
      !require_file_size(ids_path, id_bytes, error)) {
    return false;
  }
  MappedFile rows_map;
  MappedFile cols_map;
  MappedFile ids_map;
  if (!rows_map.open(rows_path, error) || !cols_map.open(cols_path, error) ||
      !ids_map.open(ids_path, error)) {
    return false;
  }
  const auto* rows = static_cast<const std::int32_t*>(rows_map.data());
  const auto* cols = static_cast<const std::int32_t*>(cols_map.data());
  const auto* source_ids = static_cast<const std::uint64_t*>(ids_map.data());
  ids.assign(static_cast<std::size_t>(count), 0);
  std::vector<std::uint8_t> seen(static_cast<std::size_t>(count), 0);
  for (std::uint64_t index = 0; index < count; ++index) {
    if (rows[index] < 0 || cols[index] < 0 ||
        static_cast<std::uint32_t>(rows[index]) >= cell_rows ||
        static_cast<std::uint32_t>(cols[index]) >= cell_cols) {
      error = "explicit cell row/column out of range at entry " +
              std::to_string(index);
      return false;
    }
    const std::uint64_t flat =
        static_cast<std::uint64_t>(rows[index]) * cell_cols +
        static_cast<std::uint32_t>(cols[index]);
    if (seen[flat] != 0) {
      error = "duplicate explicit cell row/column at entry " +
              std::to_string(index);
      return false;
    }
    seen[flat] = 1;
    ids[flat] = source_ids[index];
  }
  return true;
}

inline double normalize_position(double coordinate, std::uint32_t count) {
  return coordinate / static_cast<double>(count - 1);
}

template <typename Sink>
inline void emit_horizontal(double v0, double v1, std::uint32_t level_index,
                            float level, std::uint32_t node_row,
                            std::uint32_t node_col, std::uint32_t owner_row,
                            std::uint32_t owner_col, std::uint64_t cell_id,
                            Edge edge, std::uint32_t rows, std::uint32_t cols,
                            Sink& sink, ScanStats& stats) {
  const double d0 = v0 - static_cast<double>(level);
  const double d1 = v1 - static_cast<double>(level);
  if (!((d0 < 0.0 && d1 > 0.0) || (d0 > 0.0 && d1 < 0.0))) return;
  const double t = d0 / (d0 - d1);
  Intersection intersection;
  intersection.level_index = level_index;
  intersection.level = level;
  intersection.x = normalize_position(static_cast<double>(node_col) + t, cols);
  intersection.y = normalize_position(static_cast<double>(node_row), rows);
  intersection.cell_row = owner_row;
  intersection.cell_col = owner_col;
  intersection.cell_id = cell_id;
  intersection.edge = edge;
  intersection.direction = d0 < 0.0 ? 1 : -1;
  intersection.exact_corner = false;
  ++stats.level_counts[level_index];
  sink.emit(intersection);
}

template <typename Sink>
inline void emit_vertical(double v0, double v1, std::uint32_t level_index,
                          float level, std::uint32_t node_row,
                          std::uint32_t node_col, std::uint32_t owner_row,
                          std::uint32_t owner_col, std::uint64_t cell_id,
                          Edge edge, std::uint32_t rows, std::uint32_t cols,
                          Sink& sink, ScanStats& stats) {
  const double d0 = v0 - static_cast<double>(level);
  const double d1 = v1 - static_cast<double>(level);
  if (!((d0 < 0.0 && d1 > 0.0) || (d0 > 0.0 && d1 < 0.0))) return;
  const double t = d0 / (d0 - d1);
  Intersection intersection;
  intersection.level_index = level_index;
  intersection.level = level;
  intersection.x = normalize_position(static_cast<double>(node_col), cols);
  intersection.y = normalize_position(static_cast<double>(node_row) + t, rows);
  intersection.cell_row = owner_row;
  intersection.cell_col = owner_col;
  intersection.cell_id = cell_id;
  intersection.edge = edge;
  intersection.direction = d0 < 0.0 ? 1 : -1;
  intersection.exact_corner = false;
  ++stats.level_counts[level_index];
  sink.emit(intersection);
}

template <typename Sink>
inline void emit_exact_node(const GridView& grid, std::uint32_t node_row,
                            std::uint32_t node_col, std::uint32_t owner_row,
                            std::uint32_t owner_col, std::uint64_t cell_id,
                            Sink& sink, ScanStats& stats) {
  const float center =
      grid.field[static_cast<std::uint64_t>(node_row) * grid.cols + node_col];
  const double center_value = static_cast<double>(center);
  const LevelDef* begin = grid.sorted_levels;
  const LevelDef* end = begin + grid.level_count;
  auto it = std::lower_bound(
      begin, end, center_value,
      [](const LevelDef& level, double value) {
        return static_cast<double>(level.value) < value;
      });
  if (it == end || static_cast<double>(it->value) != center_value) return;

  bool has_less = false;
  bool has_greater = false;
  bool has_different = false;
  int direction = 0;

  auto inspect = [&](std::uint32_t row, std::uint32_t col) {
    if (row >= grid.rows || col >= grid.cols) return;
    const float neighbor =
        grid.field[static_cast<std::uint64_t>(row) * grid.cols + col];
    if (is_missing(neighbor, grid.missing)) return;
    const double value = static_cast<double>(neighbor);
    if (value < center_value) {
      has_less = true;
      has_different = true;
      if (direction == 0) direction = -1;
    } else if (value > center_value) {
      has_greater = true;
      has_different = true;
      if (direction == 0) direction = 1;
    }
  };

  // Direction is defined by the first non-equal valid neighbour in this stable
  // order: right, left, down, up.
  if (node_col + 1 < grid.cols) inspect(node_row, node_col + 1);
  if (node_col > 0) inspect(node_row, node_col - 1);
  if (node_row + 1 < grid.rows) inspect(node_row + 1, node_col);
  if (node_row > 0) inspect(node_row - 1, node_col);

  const bool on_boundary = node_row == 0 || node_col == 0 ||
                           node_row + 1 == grid.rows || node_col + 1 == grid.cols;
  if (!((has_less && has_greater) || (on_boundary && has_different))) return;

  for (const LevelDef* level = it;
       level != end && static_cast<double>(level->value) == center_value;
       ++level) {
    Intersection intersection;
    intersection.level_index = level->input_index;
    intersection.level = level->value;
    intersection.x = normalize_position(static_cast<double>(node_col), grid.cols);
    intersection.y = normalize_position(static_cast<double>(node_row), grid.rows);
    intersection.cell_row = owner_row;
    intersection.cell_col = owner_col;
    intersection.cell_id = cell_id;
    intersection.edge = Edge::kCorner;
    intersection.direction = static_cast<std::int8_t>(direction);
    intersection.exact_corner = true;
    ++stats.level_counts[level->input_index];
    sink.emit(intersection);
  }
}

}  // namespace

bool is_missing(float value, float sentinel) {
  if (!std::isfinite(value)) return true;
  if (std::isnan(sentinel)) return false;
  return value == sentinel;
}

MappedFile::~MappedFile() { reset(); }

MappedFile::MappedFile(MappedFile&& other) noexcept
    : data_(other.data_), size_(other.size_) {
  other.data_ = nullptr;
  other.size_ = 0;
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
  if (this != &other) {
    reset();
    data_ = other.data_;
    size_ = other.size_;
    other.data_ = nullptr;
    other.size_ = 0;
  }
  return *this;
}

bool MappedFile::open(const std::string& path, std::string& error) {
  reset();
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    error = "cannot open " + path + ": " + std::strerror(errno);
    return false;
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0) {
    error = "cannot stat " + path + ": " + std::strerror(errno);
    ::close(fd);
    return false;
  }
  if (!S_ISREG(st.st_mode)) {
    error = "not a regular file: " + path;
    ::close(fd);
    return false;
  }
  size_ = static_cast<std::size_t>(st.st_size);
  if (size_ == 0) {
    ::close(fd);
    return true;
  }
  void* mapped = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
  ::close(fd);
  if (mapped == MAP_FAILED) {
    error = "cannot mmap " + path + ": " + std::strerror(errno);
    size_ = 0;
    return false;
  }
  data_ = mapped;
  return true;
}

void MappedFile::reset() {
  if (data_ != nullptr) {
    ::munmap(data_, size_);
    data_ = nullptr;
    size_ = 0;
  }
}

GridView Batch::view() const {
  GridView grid;
  grid.rows = rows;
  grid.cols = cols;
  grid.cell_rows = cell_rows;
  grid.cell_cols = cell_cols;
  grid.missing = missing;
  grid.field = field_;
  grid.cell_ids = cell_ids_;
  grid.sorted_levels = sorted_levels.data();
  grid.level_count = static_cast<std::uint32_t>(sorted_levels.size());
  return grid;
}

bool load_batch(const std::string& manifest_or_directory, bool strict_cells,
                Batch& batch, std::string& error) {
  namespace fs = std::filesystem;
  batch = Batch{};
  fs::path manifest(manifest_or_directory);
  std::error_code ec;
  if (fs::is_directory(manifest, ec)) manifest /= "batch.txt";
  manifest = fs::absolute(manifest, ec).lexically_normal();
  if (ec) {
    error = "cannot resolve manifest path: " + ec.message();
    return false;
  }
  batch.manifest_path = manifest.string();
  batch.directory = manifest.parent_path().string();

  std::unordered_map<std::string, std::string> values;
  std::vector<TileDef> tiles;
  if (!load_manifest_text(batch.manifest_path, values, tiles, error)) {
    return false;
  }

  std::string text;
  auto name_it = values.find("name");
  batch.name = name_it == values.end() ? "batch" : name_it->second;
  if (!get_required(values, "rows", text, error) || !parse_u32(text, batch.rows)) {
    if (error.empty()) error = "invalid rows";
    return false;
  }
  if (!get_required(values, "cols", text, error) || !parse_u32(text, batch.cols)) {
    if (error.empty()) error = "invalid cols";
    return false;
  }
  if (batch.rows < 2 || batch.cols < 2) {
    error = "rows and cols must both be at least 2";
    return false;
  }
  batch.cell_rows = batch.rows - 1;
  batch.cell_cols = batch.cols - 1;

  if (!get_required(values, "missing", text, error) ||
      !parse_float(text, batch.missing)) {
    if (error.empty()) error = "invalid missing sentinel";
    return false;
  }

  std::string level_count_text;
  std::uint32_t level_count = 0;
  if (!get_required(values, "level_count", level_count_text, error) ||
      !parse_u32(level_count_text, level_count)) {
    if (error.empty()) error = "invalid level_count";
    return false;
  }
  if (level_count == 0 || level_count > kMaxLevels) {
    error = "level_count must be in [1, 64]";
    return false;
  }
  std::string levels_path_text;
  if (!get_required(values, "levels", levels_path_text, error)) return false;
  const std::string levels_path = join_path(batch.directory, levels_path_text);
  if (!require_file_size(levels_path,
                         static_cast<std::uint64_t>(level_count) * sizeof(float),
                         error)) {
    return false;
  }
  if (!read_vector_file(levels_path, batch.levels, error)) return false;
  for (float level : batch.levels) {
    if (!std::isfinite(level)) {
      error = "contour levels must be finite";
      return false;
    }
  }
  batch.sorted_levels.reserve(level_count);
  for (std::uint32_t index = 0; index < level_count; ++index) {
    batch.sorted_levels.push_back(LevelDef{batch.levels[index], index});
  }
  std::sort(batch.sorted_levels.begin(), batch.sorted_levels.end(),
            [](const LevelDef& left, const LevelDef& right) {
              if (left.value != right.value) return left.value < right.value;
              return left.input_index < right.input_index;
            });

  auto get_optional = [&](const std::string& key, std::string& result) {
    auto it = values.find(key);
    if (it == values.end()) return false;
    result = it->second;
    return true;
  };
  std::string expected_text;
  if (get_optional("expected_dir", expected_text)) {
    batch.expected_dir = join_path(batch.directory, expected_text);
  }

  std::string field_mode = "single";
  get_optional("field_mode", field_mode);
  const std::uint64_t point_count =
      static_cast<std::uint64_t>(batch.rows) * batch.cols;
  std::uint64_t field_bytes = 0;
  if (!checked_size(point_count, sizeof(float), field_bytes)) {
    error = "field size overflow";
    return false;
  }

  if (field_mode == "single") {
    std::string field_text;
    if (!get_required(values, "field", field_text, error)) return false;
    const std::string field_path = join_path(batch.directory, field_text);
    if (!require_file_size(field_path, field_bytes, error)) return false;
    if (!batch.field_map_.open(field_path, error)) return false;
    batch.field_ = static_cast<const float*>(batch.field_map_.data());
  } else if (field_mode == "tiles") {
    if (tiles.empty()) {
      error = "field_mode tiles requires at least one tile line";
      return false;
    }
    batch.field_is_tiled = true;
    batch.field_storage_.assign(static_cast<std::size_t>(point_count), 0.0f);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(point_count), 0);
    for (const TileDef& tile : tiles) {
      if (tile.rows == 0 || tile.cols == 0 ||
          static_cast<std::uint64_t>(tile.row0) + tile.rows > batch.rows ||
          static_cast<std::uint64_t>(tile.col0) + tile.cols > batch.cols) {
        error = "tile range is outside the field";
        return false;
      }
      std::uint64_t tile_points = 0;
      std::uint64_t tile_bytes = 0;
      if (!checked_size(static_cast<std::uint64_t>(tile.rows) * tile.cols,
                        sizeof(float), tile_bytes)) {
        error = "tile size overflow";
        return false;
      }
      tile_points = static_cast<std::uint64_t>(tile.rows) * tile.cols;
      const std::string tile_path = join_path(batch.directory, tile.path);
      if (!require_file_size(tile_path, tile_bytes, error)) return false;
      std::vector<float> tile_values(static_cast<std::size_t>(tile_points));
      if (!read_file_bytes(tile_path, tile_values.data(),
                           static_cast<std::size_t>(tile_bytes), error)) {
        return false;
      }
      std::uint64_t source = 0;
      for (std::uint32_t row = 0; row < tile.rows; ++row) {
        const std::uint64_t destination =
            static_cast<std::uint64_t>(tile.row0 + row) * batch.cols +
            tile.col0;
        for (std::uint32_t col = 0; col < tile.cols; ++col, ++source) {
          const std::uint64_t flat = destination + col;
          if (covered[flat] != 0) {
            std::uint32_t before;
            std::memcpy(&before, &batch.field_storage_[flat], sizeof(float));
            std::uint32_t after;
            std::memcpy(&after, &tile_values[source], sizeof(float));
            if (before != after) {
              error = "overlapping tiles disagree at node index " +
                      std::to_string(flat);
              return false;
            }
          } else {
            covered[flat] = 1;
            batch.field_storage_[flat] = tile_values[source];
          }
        }
      }
    }
    for (std::uint64_t index = 0; index < point_count; ++index) {
      if (covered[index] == 0) {
        error = "tiles do not cover node index " + std::to_string(index);
        return false;
      }
    }
    batch.field_ = batch.field_storage_.data();
  } else {
    error = "field_mode must be single or tiles";
    return false;
  }

  std::string cell_rows_text;
  std::string cell_cols_text;
  std::string cell_ids_text;
  if (!get_required(values, "cell_rows", cell_rows_text, error) ||
      !get_required(values, "cell_cols", cell_cols_text, error) ||
      !get_required(values, "cell_ids", cell_ids_text, error)) {
    return false;
  }
  const std::string cell_rows_path = join_path(batch.directory, cell_rows_text);
  const std::string cell_cols_path = join_path(batch.directory, cell_cols_text);
  const std::string cell_ids_path = join_path(batch.directory, cell_ids_text);
  batch.cell_layout = "row-major";
  get_optional("cell_layout", batch.cell_layout);

  const std::uint64_t cell_count =
      static_cast<std::uint64_t>(batch.cell_rows) * batch.cell_cols;
  std::uint64_t cell_coord_bytes = 0;
  if (!checked_size(cell_count, sizeof(std::int32_t), cell_coord_bytes)) {
    error = "cell coordinate table size overflow";
    return false;
  }
  if (!require_file_size(cell_rows_path, cell_coord_bytes, error) ||
      !require_file_size(cell_cols_path, cell_coord_bytes, error)) {
    return false;
  }
  std::uint64_t id_bytes = 0;
  if (!checked_size(cell_count, sizeof(std::uint64_t), id_bytes)) {
    error = "cell id table size overflow";
    return false;
  }
  if (batch.cell_layout == "row-major") {
    if (!require_file_size(cell_ids_path, id_bytes, error)) return false;
    if (strict_cells &&
        !validate_row_major_cells(cell_rows_path, cell_cols_path,
                                  batch.cell_rows, batch.cell_cols, error)) {
      return false;
    }
    if (!batch.cell_ids_map_.open(cell_ids_path, error)) return false;
    batch.cell_ids_ = static_cast<const std::uint64_t*>(batch.cell_ids_map_.data());
  } else if (batch.cell_layout == "explicit") {
    if (!build_explicit_cell_table(cell_rows_path, cell_cols_path, cell_ids_path,
                                   batch.cell_rows, batch.cell_cols,
                                   batch.cell_ids_storage_, error)) {
      return false;
    }
    batch.cell_ids_ = batch.cell_ids_storage_.data();
  } else {
    error = "cell_layout must be row-major or explicit";
    return false;
  }
  return true;
}

void scan_cell_rows(const GridView& grid, std::uint32_t row_begin,
                    std::uint32_t row_end, std::uint32_t block_cols,
                    EmitSink& sink, ScanStats& stats, std::string& error) {
  if (row_begin >= row_end || row_end > grid.cell_rows) {
    error = "invalid cell row range";
    return;
  }
  if (block_cols == 0) block_cols = grid.cell_cols;
  for (std::uint32_t row = row_begin; row < row_end; ++row) {
    const float* top = grid.field + static_cast<std::uint64_t>(row) * grid.cols;
    const float* bottom = top + grid.cols;
    const std::uint64_t id_row = static_cast<std::uint64_t>(row) * grid.cell_cols;
    for (std::uint32_t col_begin = 0; col_begin < grid.cell_cols;
         col_begin += block_cols) {
      const std::uint32_t col_end =
          std::min<std::uint32_t>(grid.cell_cols, col_begin + block_cols);
      for (std::uint32_t col = col_begin; col < col_end; ++col) {
        const float a = top[col];
        const float b = top[col + 1];
        const float d = bottom[col];
        const float e = bottom[col + 1];

        const bool a_missing = is_missing(a, grid.missing);
        const bool b_missing = is_missing(b, grid.missing);
        const bool d_missing = is_missing(d, grid.missing);
        const bool e_missing = is_missing(e, grid.missing);
        if (!a_missing) {
          if (a < stats.field_min) stats.field_min = a;
          if (a > stats.field_max) stats.field_max = a;
        }
        if (!b_missing) {
          if (b < stats.field_min) stats.field_min = b;
          if (b > stats.field_max) stats.field_max = b;
        }
        if (!d_missing) {
          if (d < stats.field_min) stats.field_min = d;
          if (d > stats.field_max) stats.field_max = d;
        }
        if (!e_missing) {
          if (e < stats.field_min) stats.field_min = e;
          if (e > stats.field_max) stats.field_max = e;
        }
        if (a_missing || b_missing || d_missing || e_missing) {
          ++stats.missing_cells;
          continue;
        }

        const std::uint64_t cell_id = grid.cell_ids[id_row + col];
        const LevelDef* levels = grid.sorted_levels;
        const LevelDef* levels_end = levels + grid.level_count;

        auto level_begin = [&](double low) {
          return std::lower_bound(
              levels, levels_end, low,
              [](const LevelDef& level, double value) {
                return static_cast<double>(level.value) < value;
              });
        };

        const double edge_min_top = std::min<double>(a, b);
        const double edge_max_top = std::max<double>(a, b);
        for (const LevelDef* level = level_begin(edge_min_top);
             level != levels_end &&
             static_cast<double>(level->value) < edge_max_top;
             ++level) {
          emit_horizontal(a, b, level->input_index, level->value, row, col, row,
                          col, cell_id, Edge::kTop, grid.rows, grid.cols, sink,
                          stats);
        }

        const double edge_min_left = std::min<double>(a, d);
        const double edge_max_left = std::max<double>(a, d);
        for (const LevelDef* level = level_begin(edge_min_left);
             level != levels_end &&
             static_cast<double>(level->value) < edge_max_left;
             ++level) {
          emit_vertical(a, d, level->input_index, level->value, row, col, row,
                        col, cell_id, Edge::kLeft, grid.rows, grid.cols, sink,
                        stats);
        }

        if (row + 2 == grid.rows) {
          const double edge_min_bottom = std::min<double>(d, e);
          const double edge_max_bottom = std::max<double>(d, e);
          for (const LevelDef* level = level_begin(edge_min_bottom);
               level != levels_end &&
               static_cast<double>(level->value) < edge_max_bottom;
               ++level) {
            emit_horizontal(d, e, level->input_index, level->value, row + 1, col,
                            row, col, cell_id, Edge::kBottom, grid.rows,
                            grid.cols, sink, stats);
          }
        }

        if (col + 2 == grid.cols) {
          const double edge_min_right = std::min<double>(b, e);
          const double edge_max_right = std::max<double>(b, e);
          for (const LevelDef* level = level_begin(edge_min_right);
               level != levels_end &&
               static_cast<double>(level->value) < edge_max_right;
               ++level) {
            emit_vertical(b, e, level->input_index, level->value, row, col + 1,
                          row, col, cell_id, Edge::kRight, grid.rows, grid.cols,
                          sink, stats);
          }
        }

        emit_exact_node(grid, row, col, row, col, cell_id, sink, stats);
        if (row + 2 == grid.rows) {
          emit_exact_node(grid, row + 1, col, row, col, cell_id, sink, stats);
        }
        if (col + 2 == grid.cols) {
          emit_exact_node(grid, row, col + 1, row, col, cell_id, sink, stats);
        }
        if (row + 2 == grid.rows && col + 2 == grid.cols) {
          emit_exact_node(grid, row + 1, col + 1, row, col, cell_id, sink,
                          stats);
        }
      }
    }
  }
}

}  // namespace contour
