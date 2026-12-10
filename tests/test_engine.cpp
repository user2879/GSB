#include "bridge/engine.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "bridge/table.hpp"

namespace {

using Point = std::tuple<std::string, std::uint64_t, double, double, double>;

std::filesystem::path fresh_directory(const std::string& name) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / ("bridge_engine_" + name);
  std::error_code error;
  std::filesystem::remove_all(path, error);
  std::filesystem::create_directories(path, error);
  return path;
}

bridge::Grid make_grid() {
  bridge::Grid::Axes axes{std::vector<double>{0.0, 10.0},
                          std::vector<double>{0.0, 20.0},
                          std::vector<double>{0.0, 30.0}};
  std::vector<double> values;
  for (std::size_t i = 0; i < 2; ++i) {
    for (std::size_t j = 0; j < 2; ++j) {
      for (std::size_t k = 0; k < 2; ++k) {
        values.push_back(0.5 + 0.1 * static_cast<double>(i) +
                         0.2 * static_cast<double>(j) +
                         0.3 * static_cast<double>(k));
      }
    }
  }
  return bridge::Grid(std::move(axes), std::move(values));
}

std::vector<Point> sample_points() {
  return {
      {"B1", 0, 0.0, 0.0, 0.0},
      {"B1", 1, 10.0, 20.0, 30.0},
      {"B1", 2, 3.0, 7.0, 11.0},
      {"B2", 3, -5.0, 4.0, 13.0},
      {"B2", 4, 12.5, 5.0, 21.0},
      {"B2", 5, 1.0, 0.0, 0.0},
      {"B2", 6, 9.0, 20.0, 30.0},
      {"B2", 7, 8.0, 18.0, 27.0},
      {"B3", 8, 0.0, 10.0, 15.0},
      {"B3", 9, 10.0, 10.0, 15.0},
  };
}

std::string query_text(const bridge::Grid& grid,
                       const std::vector<Point>& points,
                       const std::string& forced_batch = {}) {
  std::ostringstream out;
  out << "batch,point_index,temperature,traffic,age,reference\n";
  out << std::setprecision(17);
  for (const Point& point : points) {
    const std::string& batch = forced_batch.empty()
                                   ? std::get<0>(point)
                                   : forced_batch;
    const double expected = grid.evaluate(std::get<2>(point),
                                          std::get<3>(point),
                                          std::get<4>(point))
                                .coefficient;
    out << batch << ',' << std::get<1>(point) << ',' << std::get<2>(point)
        << ',' << std::get<3>(point) << ',' << std::get<4>(point) << ','
        << expected << '\n';
  }
  return out.str();
}

std::filesystem::path write_file(const std::filesystem::path& directory,
                                 const std::string& name,
                                 const std::string& text) {
  const std::filesystem::path path = directory / name;
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
  return path;
}

bridge::ScopeConfig config_for(std::size_t threads = 2,
                               std::uint64_t max_points = 20) {
  bridge::ScopeConfig config;
  config.temperature_nodes = {true, 2, 64};
  config.traffic_nodes = {true, 2, 48};
  config.age_nodes = {true, 2, 32};
  config.batch_points = {true, 1, max_points};
  config.batch_count = {true, 1, 5};
  config.worker_threads = threads;
  return config;
}

bridge::RunResult run_fixture(const bridge::Grid& grid,
                              const std::filesystem::path& query_path,
                              const std::filesystem::path& output_dir,
                              std::size_t threads,
                              std::uint64_t max_points = 20) {
  const bridge::TableSpec queries =
      bridge::TableSpec::scan(query_path.string(), bridge::TableRole::Query);
  bridge::EngineOptions options;
  options.grid = &grid;
  options.queries = &queries;
  options.config = config_for(threads, max_points);
  options.output_dir = output_dir.string();
  return bridge::run_engine(options);
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  std::ostringstream text;
  text << input.rdbuf();
  return text.str();
}

std::map<std::uint64_t, double> coefficient_by_point(
    const std::filesystem::path& path) {
  std::ifstream input(path);
  std::string line;
  std::getline(input, line);
  std::map<std::uint64_t, double> values;
  while (std::getline(input, line)) {
    std::vector<std::string> fields;
    std::stringstream stream(line);
    std::string field;
    while (std::getline(stream, field, ',')) {
      fields.push_back(field);
    }
    if (fields.size() < 5U) {
      ADD_FAILURE() << "short coefficients row: " << line;
      continue;
    }
    values[std::stoull(fields[2])] = std::stod(fields[3]);
  }
  return values;
}

}  // namespace

TEST(Engine, MixedBatchSizesProduceCompleteAccurateOutput) {
  const bridge::Grid grid = make_grid();
  const std::filesystem::path directory = fresh_directory("mixed");
  const auto query_path =
      write_file(directory, "queries.csv", query_text(grid, sample_points()));
  const auto output = directory / "out";

  const bridge::RunResult result = run_fixture(grid, query_path, output, 2);
  ASSERT_EQ(result.batches.size(), 3U);
  EXPECT_EQ(result.batches[0].point_count, 3U);
  EXPECT_EQ(result.batches[1].point_count, 5U);
  EXPECT_EQ(result.batches[2].point_count, 2U);
  EXPECT_EQ(result.total_points, 10U);
  EXPECT_EQ(result.total_compared, 10U);
  EXPECT_EQ(result.total_within_tight, 10U);
  EXPECT_TRUE(result.reference_evaluated);
  EXPECT_TRUE(result.accuracy_pass);
  EXPECT_TRUE(result.boundary_pass);
  EXPECT_EQ(result.total_out_of_range, 0U);
  EXPECT_EQ(result.total_invalid_input, 0U);
  EXPECT_TRUE(result.pass) << read_file(output / "summary.json");
  EXPECT_EQ(coefficient_by_point(output / "coefficients.csv").size(), 10U);
}

TEST(Engine, ThreadsAndBatchPartitionDoNotChangePointResults) {
  const bridge::Grid grid = make_grid();
  const std::filesystem::path directory = fresh_directory("determinism");
  const std::vector<Point> points = sample_points();
  const auto mixed = write_file(directory, "mixed.csv",
                                query_text(grid, points));
  const auto single = write_file(directory, "single.csv",
                                 query_text(grid, points, "B1"));

  const auto one_thread = directory / "one_thread";
  const auto four_threads = directory / "four_threads";
  const auto one_batch = directory / "one_batch";
  const bridge::RunResult first =
      run_fixture(grid, mixed, one_thread, 1);
  const bridge::RunResult second =
      run_fixture(grid, mixed, four_threads, 4);
  const bridge::RunResult third =
      run_fixture(grid, single, one_batch, 4);

  ASSERT_TRUE(first.accuracy_pass);
  ASSERT_TRUE(second.accuracy_pass);
  ASSERT_TRUE(third.accuracy_pass);
  EXPECT_EQ(read_file(one_thread / "coefficients.csv"),
            read_file(four_threads / "coefficients.csv"));
  const auto mixed_values = coefficient_by_point(one_thread / "coefficients.csv");
  const auto single_values = coefficient_by_point(one_batch / "coefficients.csv");
  EXPECT_EQ(mixed_values, single_values);
}

TEST(Engine, ReusedChunksDoNotLeakAcrossMixedBatchSizes) {
  const bridge::Grid grid = make_grid();
  const std::filesystem::path directory = fresh_directory("chunk_reuse");
  std::vector<Point> points;
  points.reserve(10004);
  for (std::uint64_t i = 0; i < 10001; ++i) {
    points.emplace_back("B1", i, 0.0, 0.0, 0.0);
  }
  for (std::uint64_t i = 0; i < 3; ++i) {
    points.emplace_back("B2", i, 10.0, 20.0, 30.0);
  }
  const auto query_path =
      write_file(directory, "mixed_large.csv", query_text(grid, points));
  const auto output = directory / "out";

  const bridge::RunResult result =
      run_fixture(grid, query_path, output, 4, 20000);
  ASSERT_EQ(result.batches.size(), 2U);
  EXPECT_EQ(result.batches[0].point_count, 10001U);
  EXPECT_EQ(result.batches[0].report.points, 10001U);
  EXPECT_EQ(result.batches[1].point_count, 3U);
  EXPECT_EQ(result.batches[1].report.points, 3U);
  EXPECT_EQ(result.total_points, 10004U);
  const std::string coefficients = read_file(output / "coefficients.csv");
  EXPECT_EQ(static_cast<std::size_t>(std::count(coefficients.begin(),
                                                coefficients.end(), '\n')),
            10005);
  EXPECT_TRUE(result.accuracy_pass);
}
