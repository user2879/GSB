#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "bridge/error.hpp"

namespace bridge {

enum class Axis : std::uint8_t { Temperature = 0, Traffic = 1, Age = 2 };

enum class EvalStatus : std::uint8_t {
  Ok = 0,
  OutOfRange = 1,
  InvalidInput = 2,
  NonFiniteResult = 3,
};

const char* axis_name(Axis axis) noexcept;
const char* eval_status_name(EvalStatus status) noexcept;

struct GridEvalResult {
  double coefficient = std::numeric_limits<double>::quiet_NaN();
  EvalStatus status = EvalStatus::InvalidInput;
  bool extrapolated = false;
};

struct GridShape {
  std::size_t temperature = 0;
  std::size_t traffic = 0;
  std::size_t age = 0;
};

class Grid {
 public:
  using Axes = std::array<std::vector<double>, 3>;

  Grid() = default;
  Grid(Axes axes, std::vector<double> coefficients);

  static Grid load(const std::string& path);

  const Axes& axes() const noexcept { return axes_; }
  const std::vector<double>& coefficients() const noexcept {
    return coefficients_;
  }
  std::vector<double>& coefficients() noexcept { return coefficients_; }
  GridShape shape() const noexcept;
  std::size_t node_count() const noexcept { return coefficients_.size(); }

  GridEvalResult evaluate(double temperature, double traffic,
                          double age) const noexcept;

  double node(std::size_t i, std::size_t j, std::size_t k) const noexcept;

 private:
  struct AxisLocation {
    std::size_t index = 0;
    double fraction = 0.0;
    bool extrapolated = false;
    bool valid = true;
  };

  static AxisLocation locate_axis(const std::vector<double>& nodes,
                                  double value) noexcept;
  std::size_t index(std::size_t i, std::size_t j,
                    std::size_t k) const noexcept;

  Axes axes_{};
  std::vector<double> coefficients_;
};

inline double Grid::node(std::size_t i, std::size_t j,
                         std::size_t k) const noexcept {
  return coefficients_[index(i, j, k)];
}

inline std::size_t Grid::index(std::size_t i, std::size_t j,
                               std::size_t k) const noexcept {
  const std::size_t ny = axes_[1].size();
  const std::size_t nz = axes_[2].size();
  return (i * ny + j) * nz + k;
}

inline Grid::AxisLocation Grid::locate_axis(
    const std::vector<double>& nodes, double value) noexcept {
  AxisLocation result;
  const std::size_t n = nodes.size();
  if (n < 2 || !std::isfinite(value)) {
    result.valid = false;
    return result;
  }

  const double first = nodes.front();
  const double last = nodes.back();
  if (value < first) {
    const double step = nodes[1] - nodes[0];
    const double distance = first - value;
    if (!(step > 0.0) || distance > step) {
      result.valid = false;
      result.extrapolated = true;
      return result;
    }
    result.index = 0;
    result.fraction = -distance / step;
    result.extrapolated = true;
    return result;
  }
  if (value > last) {
    const double step = nodes[n - 1] - nodes[n - 2];
    const double distance = value - last;
    if (!(step > 0.0) || distance > step) {
      result.valid = false;
      result.extrapolated = true;
      return result;
    }
    result.index = n - 2;
    result.fraction = 1.0 + distance / step;
    result.extrapolated = true;
    return result;
  }
  if (value == last) {
    result.index = n - 2;
    result.fraction = 1.0;
    return result;
  }

  std::size_t lo = 0;
  std::size_t hi = n;
  while (lo + 1 < hi) {
    const std::size_t mid = lo + (hi - lo) / 2;
    if (nodes[mid] <= value) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  result.index = lo;
  const double step = nodes[lo + 1] - nodes[lo];
  if (!(step > 0.0)) {
    result.valid = false;
    return result;
  }
  result.fraction = (value - nodes[lo]) / step;
  return result;
}

inline GridEvalResult Grid::evaluate(double temperature, double traffic,
                                     double age) const noexcept {
  GridEvalResult result;
  if (axes_[0].size() < 2 || axes_[1].size() < 2 || axes_[2].size() < 2 ||
      coefficients_.empty()) {
    return result;
  }
  if (!std::isfinite(temperature) || !std::isfinite(traffic) ||
      !std::isfinite(age)) {
    result.status = EvalStatus::InvalidInput;
    return result;
  }

  const AxisLocation x = locate_axis(axes_[0], temperature);
  const AxisLocation y = locate_axis(axes_[1], traffic);
  const AxisLocation z = locate_axis(axes_[2], age);
  if (!x.valid || !y.valid || !z.valid) {
    result.status = EvalStatus::OutOfRange;
    result.extrapolated = x.extrapolated || y.extrapolated || z.extrapolated;
    return result;
  }

  const std::size_t ny = axes_[1].size();
  const std::size_t nz = axes_[2].size();
  const std::size_t stride_y = nz;
  const std::size_t stride_x = ny * nz;
  const double* base =
      coefficients_.data() + x.index * stride_x + y.index * stride_y + z.index;

  const double v000 = base[0];
  const double v001 = base[1];
  const double v010 = base[stride_y];
  const double v011 = base[stride_y + 1];
  const double v100 = base[stride_x];
  const double v101 = base[stride_x + 1];
  const double v110 = base[stride_x + stride_y];
  const double v111 = base[stride_x + stride_y + 1];

  const auto interpolate = [](double a, double b, double fraction) {
    if (fraction == 0.0) {
      return a;
    }
    if (fraction == 1.0) {
      return b;
    }
    return a + fraction * (b - a);
  };
  const double c00 = interpolate(v000, v001, z.fraction);
  const double c01 = interpolate(v010, v011, z.fraction);
  const double c10 = interpolate(v100, v101, z.fraction);
  const double c11 = interpolate(v110, v111, z.fraction);
  const double c0 = interpolate(c00, c01, y.fraction);
  const double c1 = interpolate(c10, c11, y.fraction);
  const double value = interpolate(c0, c1, x.fraction);

  if (!std::isfinite(value)) {
    result.status = EvalStatus::NonFiniteResult;
    result.extrapolated = x.extrapolated || y.extrapolated || z.extrapolated;
    return result;
  }
  result.coefficient = value;
  result.status = EvalStatus::Ok;
  result.extrapolated = x.extrapolated || y.extrapolated || z.extrapolated;
  return result;
}

}  // namespace bridge
