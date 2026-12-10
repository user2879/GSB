#include "bridge/grid.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "bridge/error.hpp"
#include "bridge/json.hpp"
#include "bridge/text.hpp"

namespace bridge {
namespace {

std::size_t checked_product(std::size_t a, std::size_t b, std::size_t c,
                            const std::string& source) {
  if (a == 0 || b == 0 || c == 0 ||
      a > std::numeric_limits<std::size_t>::max() / b) {
    throw AppError(ErrorCode::Grid, "invalid grid dimensions in " + source);
  }
  const std::size_t ab = a * b;
  if (ab > std::numeric_limits<std::size_t>::max() / c) {
    throw AppError(ErrorCode::Grid, "grid is too large in " + source);
  }
  return ab * c;
}

bool axis_name_matches(std::string_view normalized, Axis axis) {
  const std::string key = normalize_name(normalized);
  switch (axis) {
    case Axis::Temperature:
      return key == "temperature" || key == "temperature_nodes" ||
             key == "temperature_axis" || key == "temp" ||
             key == "temp_nodes" || key == "temp_axis" || key == "温度" ||
             key == "x";
    case Axis::Traffic:
      return key == "traffic" || key == "traffic_nodes" || key == "flow" ||
             key == "traffic_flow" || key == "flow_nodes" ||
             key == "traffic_axis" || key == "flow_axis" ||
             key == "traffic_flow_nodes" || key == "车流量" || key == "流量" ||
             key == "y";
    case Axis::Age:
      return key == "age" || key == "age_nodes" || key == "structure_age" ||
             key == "structure_age_nodes" || key == "age_axis" ||
             key == "structure_age_axis" || key == "龄期" ||
             key == "结构龄期" || key == "z";
  }
  return false;
}

bool coefficient_name_matches(std::string_view normalized) {
  const std::string key = normalize_name(normalized);
  return key == "coefficient" || key == "coefficients" || key == "factor" ||
         key == "value" || key == "values" || key == "conversion" ||
         key == "conversion_factor" || key == "换算系数" || key == "系数" ||
         key == "w";
}

const JsonValue* find_grid_axis(const JsonValue& root, Axis axis) {
  static constexpr const char* temperature_keys[] = {
      "temperature", "temperature_nodes", "temperature_axis", "temp",
      "temp_nodes", "temp_axis", "温度"};
  static constexpr const char* traffic_keys[] = {
      "traffic", "traffic_nodes", "flow", "traffic_flow", "flow_nodes",
      "traffic_axis", "flow_axis", "traffic_flow_nodes", "车流量", "流量"};
  static constexpr const char* age_keys[] = {
      "age", "age_nodes", "structure_age", "structure_age_nodes", "龄期",
      "structure_age_axis", "age_axis", "结构龄期"};
  const char* const* keys = nullptr;
  std::size_t count = 0;
  switch (axis) {
    case Axis::Temperature:
      keys = temperature_keys;
      count = sizeof(temperature_keys) / sizeof(temperature_keys[0]);
      break;
    case Axis::Traffic:
      keys = traffic_keys;
      count = sizeof(traffic_keys) / sizeof(traffic_keys[0]);
      break;
    case Axis::Age:
      keys = age_keys;
      count = sizeof(age_keys) / sizeof(age_keys[0]);
      break;
  }
  for (std::size_t i = 0; i < count; ++i) {
    if (const JsonValue* value = root.find(keys[i])) {
      return value;
    }
  }
  if (const JsonValue* axes = root.find_any({"axes", "grid_axes"})) {
    for (std::size_t i = 0; i < count; ++i) {
      if (const JsonValue* value = axes->find(keys[i])) {
        return value;
      }
    }
  }
  return nullptr;
}

std::vector<double> parse_axis_json(const JsonValue& value,
                                    const std::string& source,
                                    const char* name) {
  const JsonValue* nodes = &value;
  if (value.is_object()) {
    const JsonValue* low = value.find_any({"min", "minimum", "start"});
    const JsonValue* high = value.find_any({"max", "maximum", "end"});
    const JsonValue* count = value.find_any({"count", "nodes", "size"});
    if (low != nullptr && high != nullptr && count != nullptr &&
        low->is_number() && high->is_number() && count->is_number()) {
      const std::size_t n = static_cast<std::size_t>(count->as_number());
      if (n < 2) {
        throw AppError(ErrorCode::Grid,
                       std::string("axis ") + name +
                           " must contain at least two nodes in " + source);
      }
      std::vector<double> generated(n);
      const double a = low->as_number();
      const double b = high->as_number();
      for (std::size_t i = 0; i < n; ++i) {
        generated[i] = a + (b - a) * static_cast<double>(i) /
                               static_cast<double>(n - 1);
      }
      return generated;
    }
    nodes = value.find_any({"nodes", "values", "knots", "coordinates"});
    if (nodes == nullptr) {
      throw AppError(ErrorCode::Grid,
                     std::string("cannot parse axis ") + name + " in " + source);
    }
  }
  if (!nodes->is_array()) {
    throw AppError(ErrorCode::Grid,
                   std::string("axis ") + name + " must be an array in " + source);
  }
  std::vector<double> result;
  result.reserve(nodes->as_array().size());
  for (const JsonValue& item : nodes->as_array()) {
    if (!item.is_number()) {
      throw AppError(ErrorCode::Grid,
                     std::string("axis ") + name + " contains a non-number in " +
                         source);
    }
    result.push_back(item.as_number());
  }
  return result;
}

std::vector<double> parse_coefficients_flat(const JsonValue& value,
                                            const GridShape& shape,
                                            const std::string& source) {
  if (!value.is_array()) {
    throw AppError(ErrorCode::Grid, "coefficients must be a flat or nested array in " +
                                        source);
  }
  const auto& outer = value.as_array();
  if (!outer.empty() && outer.front().is_number()) {
    const std::size_t expected = checked_product(
        shape.temperature, shape.traffic, shape.age, source);
    if (outer.size() != expected) {
      throw AppError(ErrorCode::Grid,
                     "coefficient count " + std::to_string(outer.size()) +
                         " does not match grid size " + std::to_string(expected) +
                         " in " + source);
    }
    std::vector<double> result;
    result.reserve(outer.size());
    for (const JsonValue& item : outer) {
      if (!item.is_number()) {
        throw AppError(ErrorCode::Grid, "coefficient array contains a non-number in " +
                                            source);
      }
      result.push_back(item.as_number());
    }
    return result;
  }

  if (outer.empty() || !outer.front().is_array()) {
    throw AppError(ErrorCode::Grid, "invalid nested coefficient array in " + source);
  }
  const auto& second = outer.front().as_array();
  if (second.empty() || !second.front().is_array()) {
    throw AppError(ErrorCode::Grid, "coefficients must be a 3D nested array in " +
                                        source);
  }
  const std::size_t a = outer.size();
  const std::size_t b = second.size();
  const std::size_t c = second.front().as_array().size();
  const std::size_t expected = checked_product(shape.temperature, shape.traffic,
                                                shape.age, source);
  std::vector<double> result(expected);

  bool x_major = a == shape.temperature && b == shape.traffic && c == shape.age;
  bool z_major = a == shape.age && b == shape.traffic && c == shape.temperature;
  if (!x_major && !z_major) {
    throw AppError(ErrorCode::Grid,
                   "nested coefficient dimensions do not match axes in " + source +
                       " (expected x-major [temperature][traffic][age] or "
                       "z-major [age][traffic][temperature])");
  }
  for (std::size_t i = 0; i < a; ++i) {
    const auto& plane = outer[i].as_array();
    if (plane.size() != b) {
      throw AppError(ErrorCode::Grid, "ragged coefficient array in " + source);
    }
    for (std::size_t j = 0; j < b; ++j) {
      const auto& line = plane[j].as_array();
      if (line.size() != c) {
        throw AppError(ErrorCode::Grid, "ragged coefficient array in " + source);
      }
      for (std::size_t k = 0; k < c; ++k) {
        if (!line[k].is_number()) {
          throw AppError(ErrorCode::Grid,
                         "coefficient array contains a non-number in " + source);
        }
        std::size_t ix = i;
        std::size_t iz = k;
        if (z_major) {
          ix = k;
          iz = i;
        }
        const std::size_t index =
            (ix * shape.traffic + j) * shape.age + iz;
        result[index] = line[k].as_number();
      }
    }
  }
  return result;
}

Grid load_json_grid(const std::string& path) {
  JsonValue root = JsonValue::parse_file(path);
  if (const JsonValue* nested = root.find_any({"grid", "condition_grid"})) {
    root = *nested;
  }
  if (!root.is_object()) {
    throw AppError(ErrorCode::Grid, "grid JSON root must be an object: " + path);
  }
  Grid::Axes axes;
  const char* names[] = {"temperature", "traffic", "age"};
  for (std::size_t i = 0; i < 3; ++i) {
    const JsonValue* axis = find_grid_axis(root, static_cast<Axis>(i));
    if (axis == nullptr) {
      throw AppError(ErrorCode::Grid,
                     std::string("missing grid axis ") + names[i] + " in " + path);
    }
    axes[i] = parse_axis_json(*axis, path, names[i]);
  }
  const JsonValue* coefficients =
      root.find_any({"coefficients", "factors", "values", "conversion_factors",
                     "grid", "data"});
  if (coefficients == nullptr) {
    throw AppError(ErrorCode::Grid, "missing coefficient grid in " + path);
  }
  const GridShape shape{axes[0].size(), axes[1].size(), axes[2].size()};
  std::vector<double> values = parse_coefficients_flat(*coefficients, shape, path);
  return Grid(std::move(axes), std::move(values));
}

struct TextGridRow {
  double temperature = 0.0;
  double traffic = 0.0;
  double age = 0.0;
  double coefficient = 0.0;
};

Grid load_text_grid(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw AppError(ErrorCode::Io, "cannot open grid file: " + path);
  }
  std::string line;
  std::vector<std::string_view> fields;
  std::vector<TextGridRow> rows;
  char delimiter = ',';
  bool layout_ready = false;
  int temperature_column = 0;
  int traffic_column = 1;
  int age_column = 2;
  int coefficient_column = 3;
  std::uint64_t line_number = 0;
  while (std::getline(input, line)) {
    ++line_number;
    if (is_comment_or_blank(line)) {
      continue;
    }
    if (!layout_ready) {
      delimiter = detect_delimiter(line);
      split_fields(line, delimiter, fields);
      bool header = false;
      for (const std::string_view field : fields) {
        if (axis_name_matches(field, Axis::Temperature) ||
            axis_name_matches(field, Axis::Traffic) ||
            axis_name_matches(field, Axis::Age) ||
            coefficient_name_matches(field)) {
          header = true;
          break;
        }
      }
      if (!header && !fields.empty()) {
        double probe = 0.0;
        header = !parse_double(fields[0], probe);
      }
      if (header) {
        temperature_column = traffic_column = age_column = coefficient_column = -1;
        for (std::size_t i = 0; i < fields.size(); ++i) {
          if (axis_name_matches(fields[i], Axis::Temperature)) {
            temperature_column = static_cast<int>(i);
          } else if (axis_name_matches(fields[i], Axis::Traffic)) {
            traffic_column = static_cast<int>(i);
          } else if (axis_name_matches(fields[i], Axis::Age)) {
            age_column = static_cast<int>(i);
          } else if (coefficient_name_matches(fields[i])) {
            coefficient_column = static_cast<int>(i);
          }
        }
        if (temperature_column < 0 || traffic_column < 0 || age_column < 0 ||
            coefficient_column < 0) {
          throw AppError(ErrorCode::Grid,
                         "grid header must identify three axes and a coefficient in " +
                             path);
        }
        layout_ready = true;
        continue;
      }
      if (fields.size() < 4) {
        throw AppError(ErrorCode::Grid,
                       "headerless grid rows need four columns in " + path);
      }
      layout_ready = true;
    } else {
      split_fields(line, delimiter, fields);
    }

    const std::size_t required = static_cast<std::size_t>(
        std::max({temperature_column, traffic_column, age_column,
                  coefficient_column})) + 1U;
    if (fields.size() < required) {
      throw AppError(ErrorCode::Grid,
                     "short grid row at " + path + ":" +
                         std::to_string(line_number));
    }
    TextGridRow row;
    if (!parse_double(fields[static_cast<std::size_t>(temperature_column)],
                      row.temperature) ||
        !parse_double(fields[static_cast<std::size_t>(traffic_column)],
                      row.traffic) ||
        !parse_double(fields[static_cast<std::size_t>(age_column)], row.age) ||
        !parse_double(fields[static_cast<std::size_t>(coefficient_column)],
                      row.coefficient)) {
      throw AppError(ErrorCode::Grid,
                     "non-numeric grid row at " + path + ":" +
                         std::to_string(line_number));
    }
    rows.push_back(row);
  }
  if (rows.empty()) {
    throw AppError(ErrorCode::Grid, "grid file contains no rows: " + path);
  }

  std::vector<double> xs;
  std::vector<double> ys;
  std::vector<double> zs;
  xs.reserve(rows.size());
  ys.reserve(rows.size());
  zs.reserve(rows.size());
  for (const TextGridRow& row : rows) {
    if (!std::isfinite(row.temperature) || !std::isfinite(row.traffic) ||
        !std::isfinite(row.age) || !std::isfinite(row.coefficient)) {
      throw AppError(ErrorCode::Grid, "non-finite value in grid file: " + path);
    }
    xs.push_back(row.temperature);
    ys.push_back(row.traffic);
    zs.push_back(row.age);
  }
  const auto unique_sorted = [](std::vector<double>& values) {
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
  };
  unique_sorted(xs);
  unique_sorted(ys);
  unique_sorted(zs);
  if (xs.size() < 2 || ys.size() < 2 || zs.size() < 2) {
    throw AppError(ErrorCode::Grid,
                   "grid axes need at least two distinct nodes: " + path);
  }
  const std::size_t expected = checked_product(xs.size(), ys.size(), zs.size(), path);
  std::vector<double> coefficients(expected,
                                   std::numeric_limits<double>::quiet_NaN());
  std::vector<unsigned char> seen(expected, 0);
  for (const TextGridRow& row : rows) {
    const std::size_t ix = static_cast<std::size_t>(
        std::lower_bound(xs.begin(), xs.end(), row.temperature) - xs.begin());
    const std::size_t iy = static_cast<std::size_t>(
        std::lower_bound(ys.begin(), ys.end(), row.traffic) - ys.begin());
    const std::size_t iz = static_cast<std::size_t>(
        std::lower_bound(zs.begin(), zs.end(), row.age) - zs.begin());
    const std::size_t index = (ix * ys.size() + iy) * zs.size() + iz;
    if (seen[index] != 0) {
      throw AppError(ErrorCode::Grid,
                     "duplicate grid node in " + path + " at (" +
                         std::to_string(row.temperature) + "," +
                         std::to_string(row.traffic) + "," +
                         std::to_string(row.age) + ")");
    }
    seen[index] = 1;
    coefficients[index] = row.coefficient;
  }
  for (const unsigned char flag : seen) {
    if (flag == 0) {
      throw AppError(ErrorCode::Grid,
                     "grid is missing one or more node coefficients: " + path);
    }
  }
  Grid::Axes axes{std::move(xs), std::move(ys), std::move(zs)};
  return Grid(std::move(axes), std::move(coefficients));
}

}  // namespace

const char* axis_name(Axis axis) noexcept {
  switch (axis) {
    case Axis::Temperature:
      return "temperature";
    case Axis::Traffic:
      return "traffic";
    case Axis::Age:
      return "age";
  }
  return "unknown";
}

const char* eval_status_name(EvalStatus status) noexcept {
  switch (status) {
    case EvalStatus::Ok:
      return "OK";
    case EvalStatus::OutOfRange:
      return "OUT_OF_RANGE";
    case EvalStatus::InvalidInput:
      return "INVALID_INPUT";
    case EvalStatus::NonFiniteResult:
      return "NON_FINITE_RESULT";
  }
  return "INVALID_INPUT";
}

Grid::Grid(Axes axes, std::vector<double> coefficients)
    : axes_(std::move(axes)), coefficients_(std::move(coefficients)) {
  for (std::size_t axis = 0; axis < 3; ++axis) {
    const auto& nodes = axes_[axis];
    if (nodes.size() < 2) {
      throw AppError(ErrorCode::Grid,
                     std::string("grid axis ") + axis_name(static_cast<Axis>(axis)) +
                         " needs at least two nodes");
    }
    for (std::size_t i = 0; i < nodes.size(); ++i) {
      if (!std::isfinite(nodes[i])) {
        throw AppError(ErrorCode::Grid,
                       std::string("grid axis ") +
                           axis_name(static_cast<Axis>(axis)) +
                           " contains a non-finite node");
      }
      if (i > 0 && !(nodes[i] > nodes[i - 1])) {
        throw AppError(ErrorCode::Grid,
                       std::string("grid axis ") +
                           axis_name(static_cast<Axis>(axis)) +
                           " nodes are not strictly increasing");
      }
    }
  }
  const std::size_t expected = checked_product(
      axes_[0].size(), axes_[1].size(), axes_[2].size(), "grid");
  if (coefficients_.size() != expected) {
    throw AppError(ErrorCode::Grid,
                   "coefficient count does not match grid shape");
  }
  for (const double value : coefficients_) {
    if (!std::isfinite(value)) {
      throw AppError(ErrorCode::Grid, "grid contains a non-finite coefficient");
    }
  }
}

Grid Grid::load(const std::string& path) {
  std::string extension =
      lower_ascii(std::filesystem::path(path).extension().string());
  if (extension == ".json") {
    return load_json_grid(path);
  }
  return load_text_grid(path);
}

GridShape Grid::shape() const noexcept {
  return GridShape{axes_[0].size(), axes_[1].size(), axes_[2].size()};
}

}  // namespace bridge
