#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace contour {

constexpr std::size_t kMaxLevels = 64;

enum class Edge : std::uint8_t {
  kTop = 0,
  kLeft = 1,
  kBottom = 2,
  kRight = 3,
  kCorner = 4,
};

struct Intersection {
  std::uint32_t level_index = 0;
  float level = 0.0f;
  double x = 0.0;
  double y = 0.0;
  std::uint32_t cell_row = 0;
  std::uint32_t cell_col = 0;
  std::uint64_t cell_id = 0;
  Edge edge = Edge::kTop;
  std::int8_t direction = 0;
  bool exact_corner = false;
};

struct LevelDef {
  float value = 0.0f;
  std::uint32_t input_index = 0;
};

struct GridView {
  std::uint32_t rows = 0;
  std::uint32_t cols = 0;
  std::uint32_t cell_rows = 0;
  std::uint32_t cell_cols = 0;
  float missing = 0.0f;
  const float* field = nullptr;
  const std::uint64_t* cell_ids = nullptr;
  const LevelDef* sorted_levels = nullptr;
  std::uint32_t level_count = 0;
};

struct ScanStats {
  std::uint64_t missing_cells = 0;
  std::array<std::uint64_t, kMaxLevels> level_counts{};
  double field_min = 1.0e300;
  double field_max = -1.0e300;

  std::uint64_t total_intersections() const {
    std::uint64_t total = 0;
    for (std::uint64_t count : level_counts) total += count;
    return total;
  }
};

class EmitSink {
 public:
  virtual ~EmitSink() = default;
  virtual void emit(const Intersection& intersection) = 0;
};

bool is_missing(float value, float sentinel);

// Scan half-open owner-cell row range [row_begin, row_end).  block_cols is a
// cache/scheduling hint only: it never changes ownership or output order.
void scan_cell_rows(const GridView& grid, std::uint32_t row_begin,
                    std::uint32_t row_end, std::uint32_t block_cols,
                    EmitSink& sink, ScanStats& stats, std::string& error);

bool load_batch(const std::string& manifest_or_directory, bool strict_cells,
                class Batch& batch, std::string& error);

class MappedFile {
 public:
  MappedFile() = default;
  ~MappedFile();
  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;
  MappedFile(MappedFile&& other) noexcept;
  MappedFile& operator=(MappedFile&& other) noexcept;

  bool open(const std::string& path, std::string& error);
  void reset();
  const void* data() const { return data_; }
  std::size_t size() const { return size_; }
  bool valid() const { return data_ != nullptr; }

 private:
  void* data_ = nullptr;
  std::size_t size_ = 0;
};

class Batch {
 public:
  std::string manifest_path;
  std::string directory;
  std::string name;
  std::uint32_t rows = 0;
  std::uint32_t cols = 0;
  std::uint32_t cell_rows = 0;
  std::uint32_t cell_cols = 0;
  float missing = 0.0f;
  std::vector<float> levels;
  std::vector<LevelDef> sorted_levels;
  std::string expected_dir;
  std::string cell_layout;
  bool field_is_tiled = false;

  GridView view() const;

 private:
  friend bool load_batch(const std::string&, bool, Batch&, std::string&);
  MappedFile field_map_;
  MappedFile cell_ids_map_;
  std::vector<float> field_storage_;
  std::vector<std::uint64_t> cell_ids_storage_;
  const float* field_ = nullptr;
  const std::uint64_t* cell_ids_ = nullptr;
};

}  // namespace contour
