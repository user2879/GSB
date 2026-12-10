#pragma once

#include <cstddef>

namespace bridge {

struct MemorySnapshot {
  std::size_t current_bytes = 0;
  std::size_t peak_bytes = 0;
};

MemorySnapshot read_memory_snapshot();

}  // namespace bridge
