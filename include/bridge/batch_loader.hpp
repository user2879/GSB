#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "bridge/table.hpp"

namespace bridge {

struct ParsedQueryPoint {
  std::uint64_t point_id = 0;
  double temperature = 0.0;
  double traffic = 0.0;
  double age = 0.0;
  double expected = 0.0;
};

struct ParsedReferencePoint {
  std::uint64_t point_id = 0;
  double expected = 0.0;
};

std::vector<ParsedQueryPoint> load_query_batch(
    const BatchLocation& location, const ColumnLayout& layout,
    std::size_t worker_threads);

void load_query_batch_into(const BatchLocation& location,
                           const ColumnLayout& layout,
                           std::size_t worker_threads,
                           std::vector<ParsedQueryPoint>& output);

std::vector<ParsedReferencePoint> load_reference_batch(
    const BatchLocation& location, const ColumnLayout& layout,
    std::size_t worker_threads);

void load_reference_batch_into(const BatchLocation& location,
                               const ColumnLayout& layout,
                               std::size_t worker_threads,
                               std::vector<ParsedReferencePoint>& output);

}  // namespace bridge
