#include "contour_core.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using contour::Edge;
using contour::EmitSink;
using contour::GridView;
using contour::Intersection;
using contour::LevelDef;
using contour::ScanStats;

struct CollectingSink final : EmitSink {
  std::vector<Intersection> events;
  void emit(const Intersection& intersection) override {
    events.push_back(intersection);
  }
};

int failures = 0;

void expect(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

GridView make_grid(const std::vector<float>& field, std::uint32_t rows,
                   std::uint32_t cols, const std::vector<LevelDef>& levels,
                   const std::vector<std::uint64_t>& ids, float missing,
                   std::vector<LevelDef>& sorted_levels) {
  sorted_levels = levels;
  std::sort(sorted_levels.begin(), sorted_levels.end(),
            [](const LevelDef& left, const LevelDef& right) {
              if (left.value != right.value) return left.value < right.value;
              return left.input_index < right.input_index;
            });
  GridView grid;
  grid.rows = rows;
  grid.cols = cols;
  grid.cell_rows = rows - 1;
  grid.cell_cols = cols - 1;
  grid.missing = missing;
  grid.field = field.data();
  grid.cell_ids = ids.data();
  grid.sorted_levels = sorted_levels.data();
  grid.level_count = static_cast<std::uint32_t>(sorted_levels.size());
  return grid;
}

void test_four_crossings() {
  const std::vector<float> field = {0.0f, 1.0f, 1.0f, 0.0f};
  const std::vector<LevelDef> levels = {{0.5f, 0}};
  const std::vector<std::uint64_t> ids = {42};
  std::vector<LevelDef> sorted;
  const GridView grid = make_grid(field, 2, 2, levels, ids, -9999.0f, sorted);
  CollectingSink sink;
  ScanStats stats;
  std::string error;
  contour::scan_cell_rows(grid, 0, 1, grid.cell_cols, sink, stats, error);
  expect(error.empty(), "four-crossing scan error");
  expect(sink.events.size() == 4, "four-crossing event count");
  expect(stats.missing_cells == 0, "four-crossing missing count");
  for (const Intersection& event : sink.events) {
    expect(event.cell_id == 42, "four-crossing owner id");
    expect(std::abs(event.x - 0.5) < 1e-15 || event.x == 0.0 || event.x == 1.0,
           "four-crossing coordinate");
  }
}

void test_exact_corner_deduplication() {
  const std::vector<float> field = {-1.0f, 0.0f, 1.0f,
                                    -1.0f, 0.0f, 1.0f,
                                    -1.0f, 0.0f, 1.0f};
  const std::vector<LevelDef> levels = {{0.0f, 0}};
  const std::vector<std::uint64_t> ids = {10, 11, 12, 13};
  std::vector<LevelDef> sorted;
  const GridView grid = make_grid(field, 3, 3, levels, ids, -9999.0f, sorted);
  CollectingSink sink;
  ScanStats stats;
  std::string error;
  contour::scan_cell_rows(grid, 0, 2, grid.cell_cols, sink, stats, error);
  expect(error.empty(), "corner scan error");
  std::vector<Intersection> corners;
  for (const Intersection& event : sink.events) {
    if (event.edge == Edge::kCorner) corners.push_back(event);
  }
  expect(corners.size() == 3, "exactly three exact-corner nodes");
  for (const Intersection& event : corners) {
    expect(event.exact_corner, "exact-corner flag");
    expect(event.direction == 1, "exact-corner direction follows first non-equal neighbour");
  }
  expect(sink.events.size() == corners.size(),
         "no strict edge duplication around exact corners");
}

void test_flat_region() {
  const std::vector<float> field = {5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f,
                                    5.0f, 5.0f, 5.0f};
  const std::vector<LevelDef> levels = {{5.0f, 0}};
  const std::vector<std::uint64_t> ids = {1, 2, 3, 4};
  std::vector<LevelDef> sorted;
  const GridView grid = make_grid(field, 3, 3, levels, ids, -9999.0f, sorted);
  CollectingSink sink;
  ScanStats stats;
  std::string error;
  contour::scan_cell_rows(grid, 0, 2, grid.cell_cols, sink, stats, error);
  expect(error.empty(), "flat scan error");
  expect(sink.events.empty(), "flat level emits no degenerate crossings");
  expect(stats.missing_cells == 0, "flat missing count");
}

void test_missing_cell() {
  const std::vector<float> field = {0.0f, 1.0f, -9999.0f, 0.0f};
  const std::vector<LevelDef> levels = {{0.5f, 0}};
  const std::vector<std::uint64_t> ids = {7};
  std::vector<LevelDef> sorted;
  const GridView grid = make_grid(field, 2, 2, levels, ids, -9999.0f, sorted);
  CollectingSink sink;
  ScanStats stats;
  std::string error;
  contour::scan_cell_rows(grid, 0, 1, grid.cell_cols, sink, stats, error);
  expect(error.empty(), "missing scan error");
  expect(sink.events.empty(), "missing cell emits no crossings");
  expect(stats.missing_cells == 1, "missing cell counted once");
}

void test_stripe_invariance() {
  const std::vector<float> field = {
      0.0f, 1.0f, 2.0f, 0.5f, 1.5f, 2.5f, 0.2f, 1.2f, 2.2f,
      0.8f, 1.8f, 2.8f, 0.1f, 1.1f, 2.1f, 0.9f, 1.9f, 2.9f,
      0.3f, 1.3f,
  };
  const std::vector<LevelDef> levels = {{0.4f, 0}, {1.4f, 1}, {2.4f, 2}};
  const std::vector<std::uint64_t> ids = {100, 101, 102, 103, 104,
                                          105, 106, 107, 108, 109,
                                          110, 111};
  std::vector<LevelDef> sorted;
  const GridView grid = make_grid(field, 4, 5, levels, ids, -9999.0f, sorted);
  CollectingSink whole;
  CollectingSink split;
  ScanStats whole_stats;
  ScanStats split_stats;
  std::string error;
  contour::scan_cell_rows(grid, 0, 3, grid.cell_cols, whole, whole_stats, error);
  expect(error.empty(), "whole stripe scan error");
  contour::scan_cell_rows(grid, 0, 1, grid.cell_cols, split, split_stats, error);
  contour::scan_cell_rows(grid, 1, 3, grid.cell_cols, split, split_stats, error);
  expect(error.empty(), "split stripe scan error");
  expect(whole.events.size() == split.events.size(), "stripe event count");
  expect(whole_stats.total_intersections() == split_stats.total_intersections(),
         "stripe total stats");
  for (std::size_t index = 0; index < whole.events.size(); ++index) {
    const Intersection& left = whole.events[index];
    const Intersection& right = split.events[index];
    expect(left.level_index == right.level_index, "stripe level order");
    expect(left.x == right.x && left.y == right.y, "stripe coordinate order");
    expect(left.cell_id == right.cell_id, "stripe owner order");
    expect(left.edge == right.edge, "stripe edge order");
    expect(left.direction == right.direction, "stripe direction order");
  }
}

}  // namespace

int main() {
  test_four_crossings();
  test_exact_corner_deduplication();
  test_flat_region();
  test_missing_cell();
  test_stripe_invariance();
  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "contour_core_tests: OK\n";
  return 0;
}
