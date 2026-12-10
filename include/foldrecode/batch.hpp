#pragma once

#include "foldrecode/types.hpp"

#include <string>
#include <vector>

namespace foldrecode {

struct BatchSpec {
  std::string source_path;
  std::string base_dir;
  std::vector<ColumnSpec> columns;
  std::vector<std::string> load_errors;
};

// Loads either:
//   * a FOLDBAT1 binary container (little-endian, payloads referenced in-file)
//   * a JSON manifest whose columns point at raw .bin payload files
//   * a JSON manifest with embedded base64 "data"
// Returns false only for a global/format failure.  Per-column header errors are
// retained in ColumnSpec::header_mismatch so the caller can keep processing
// the remaining columns.
bool load_batch(const std::string& path, BatchSpec* out, std::string* error);

}  // namespace foldrecode
