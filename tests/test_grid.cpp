#include "bridge/grid.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <vector>

#include <gtest/gtest.h>

namespace {

bridge::Grid make_grid() {
  bridge::Grid::Axes axes{
      std::vector<double>{10.0, 13.0, 22.0},
      std::vector<double>{0.0, 100.0, 350.0},
      std::vector<double>{0.5, 2.0, 7.0, 15.0},
  };
  std::vector<double> values;
  for (double x : axes[0]) {
    for (double y : axes[1]) {
      for (double z : axes[2]) {
        values.push_back(0.75 + 0.02 * x + 0.001 * y - 0.004 * z +
                         0.0001 * x * y / 100.0);
      }
    }
  }
  return bridge::Grid(std::move(axes), std::move(values));
}

}  // namespace

TEST(Grid, CornersAndInteriorAreFinite) {
  const bridge::Grid grid = make_grid();
  const auto& axes = grid.axes();
  for (std::size_t i = 0; i < axes[0].size(); ++i) {
    for (std::size_t j = 0; j < axes[1].size(); ++j) {
      for (std::size_t k = 0; k < axes[2].size(); ++k) {
        const bridge::GridEvalResult result = grid.evaluate(
            axes[0][i], axes[1][j], axes[2][k]);
        ASSERT_EQ(result.status, bridge::EvalStatus::Ok);
        EXPECT_NEAR(result.coefficient, grid.node(i, j, k), 1e-14);
      }
    }
  }

  const bridge::GridEvalResult interior =
      grid.evaluate(17.0, 175.0, 4.0);
  ASSERT_EQ(interior.status, bridge::EvalStatus::Ok);
  EXPECT_TRUE(std::isfinite(interior.coefficient));
}

TEST(Grid, LinearFieldIsReproducedWithLocalExtrapolation) {
  bridge::Grid::Axes axes{std::vector<double>{0.0, 1.0, 3.0},
                          std::vector<double>{0.0, 2.0, 5.0},
                          std::vector<double>{0.0, 4.0, 9.0}};
  std::vector<double> values;
  for (double x : axes[0]) {
    for (double y : axes[1]) {
      for (double z : axes[2]) {
        values.push_back(2.0 + 3.0 * x - 0.5 * y + 0.25 * z);
      }
    }
  }
  const bridge::Grid grid(std::move(axes), std::move(values));
  std::mt19937_64 random(42);
  std::uniform_real_distribution<double> x(-1.0, 4.0);
  std::uniform_real_distribution<double> y(-2.0, 7.0);
  std::uniform_real_distribution<double> z(-4.0, 13.0);
  for (int i = 0; i < 1000; ++i) {
    const double xx = x(random);
    const double yy = y(random);
    const double zz = z(random);
    const bridge::GridEvalResult result = grid.evaluate(xx, yy, zz);
    ASSERT_EQ(result.status, bridge::EvalStatus::Ok);
    const double expected = 2.0 + 3.0 * xx - 0.5 * yy + 0.25 * zz;
    EXPECT_NEAR(result.coefficient, expected, 2e-13);
  }
}

TEST(Grid, OneFullStepOutsideIsAllowedButMoreIsNot) {
  const bridge::Grid grid = make_grid();
  const auto& axes = grid.axes();
  const double lower_step = axes[0][1] - axes[0][0];
  const double upper_step = axes[2][3] - axes[2][2];

  EXPECT_EQ(grid.evaluate(axes[0][0] - lower_step, 100.0, 2.0).status,
            bridge::EvalStatus::Ok);
  EXPECT_EQ(grid.evaluate(axes[2][3] + upper_step, 100.0, 2.0).status,
            bridge::EvalStatus::Ok);
  EXPECT_EQ(grid.evaluate(axes[0][0] - lower_step * 1.001, 100.0, 2.0).status,
            bridge::EvalStatus::OutOfRange);
  EXPECT_EQ(grid.evaluate(17.0, 100.0, axes[2][3] + upper_step * 1.001).status,
            bridge::EvalStatus::OutOfRange);
}

TEST(Grid, NonFiniteCoordinatesAreInvalidInput) {
  const bridge::Grid grid = make_grid();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  EXPECT_EQ(grid.evaluate(nan, 100.0, 2.0).status,
            bridge::EvalStatus::InvalidInput);
  EXPECT_EQ(grid.evaluate(17.0, std::numeric_limits<double>::infinity(), 2.0)
                .status,
            bridge::EvalStatus::InvalidInput);
}

TEST(Grid, DegenerateNodePlaneMatchesAdjacentFace) {
  bridge::Grid::Axes axes{std::vector<double>{0.0, 5.0, 10.0},
                          std::vector<double>{0.0, 4.0, 9.0},
                          std::vector<double>{0.0, 3.0, 8.0}};
  std::vector<double> values;
  for (double x : axes[0]) {
    for (double y : axes[1]) {
      for (double z : axes[2]) {
        values.push_back(1.0 + 0.1 * x + 0.2 * y + 0.3 * z);
      }
    }
  }
  const bridge::Grid grid(std::move(axes), std::move(values));
  const double expected = 1.0 + 0.1 * 5.0 + 0.2 * 2.0 + 0.3 * 3.0;
  const bridge::GridEvalResult result = grid.evaluate(5.0, 2.0, 3.0);
  ASSERT_EQ(result.status, bridge::EvalStatus::Ok);
  EXPECT_NEAR(result.coefficient, expected, 1e-14);
}

TEST(Grid, MonotonicFieldStaysMonotonicAcrossEveryAxis) {
  bridge::Grid::Axes axes{std::vector<double>{0.0, 1.0, 4.0, 10.0},
                          std::vector<double>{0.0, 2.0, 8.0},
                          std::vector<double>{0.0, 1.0, 3.0, 7.0, 12.0}};
  std::vector<double> values;
  for (double x : axes[0]) {
    for (double y : axes[1]) {
      for (double z : axes[2]) {
        values.push_back(0.5 + 0.02 * x + 0.01 * y - 0.003 * z);
      }
    }
  }
  const bridge::Grid grid(std::move(axes), std::move(values));
  double previous = -std::numeric_limits<double>::infinity();
  for (int i = 0; i <= 200; ++i) {
    const double x = 10.0 * static_cast<double>(i) / 200.0;
    const double value = grid.evaluate(x, 4.0, 5.0).coefficient;
    EXPECT_GE(value + 1e-14, previous);
    previous = value;
  }
  previous = -std::numeric_limits<double>::infinity();
  for (int i = 0; i <= 200; ++i) {
    const double y = 8.0 * static_cast<double>(i) / 200.0;
    const double value = grid.evaluate(6.0, y, 5.0).coefficient;
    EXPECT_GE(value + 1e-14, previous);
    previous = value;
  }
  previous = std::numeric_limits<double>::infinity();
  for (int i = 0; i <= 200; ++i) {
    const double z = 12.0 * static_cast<double>(i) / 200.0;
    const double value = grid.evaluate(6.0, 4.0, z).coefficient;
    EXPECT_LE(value - 1e-14, previous);
    previous = value;
  }
}

TEST(Grid, RejectsNonIncreasingAxes) {
  EXPECT_THROW(
      (bridge::Grid(
          bridge::Grid::Axes{std::vector<double>{0.0, 1.0, 1.0},
                             std::vector<double>{0.0, 1.0},
                             std::vector<double>{0.0, 1.0}},
          std::vector<double>(12, 1.0))),
      bridge::AppError);
}

TEST(Grid, LoadsJsonAxisObjectWithNodeCount) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "bridge_grid_nodes_object.json";
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << R"({
      "temperature": {"min": 0, "max": 1, "nodes": 2},
      "traffic": {"min": 0, "max": 1, "nodes": 2},
      "age": {"min": 0, "max": 1, "nodes": 2},
      "coefficients": [1, 2, 3, 4, 5, 6, 7, 8]
    })";
  }
  const bridge::Grid grid = bridge::Grid::load(path.string());
  EXPECT_EQ(grid.shape().temperature, 2U);
  EXPECT_EQ(grid.shape().traffic, 2U);
  EXPECT_EQ(grid.shape().age, 2U);
  EXPECT_DOUBLE_EQ(grid.node(0, 0, 0), 1.0);
  EXPECT_DOUBLE_EQ(grid.node(1, 1, 1), 8.0);
}
