#include "bridge/resource.hpp"

#include <cstddef>
#include <fstream>
#include <string>

namespace bridge {

MemorySnapshot read_memory_snapshot() {
  MemorySnapshot snapshot;
  std::ifstream status("/proc/self/status");
  std::string key;
  std::string unit;
  std::size_t value = 0;
  while (status >> key) {
    if (key == "VmRSS:") {
      status >> value >> unit;
      snapshot.current_bytes = value * 1024U;
    } else if (key == "VmHWM:") {
      status >> value >> unit;
      snapshot.peak_bytes = value * 1024U;
    } else {
      std::string rest;
      std::getline(status, rest);
    }
  }
  if (snapshot.peak_bytes < snapshot.current_bytes) {
    snapshot.peak_bytes = snapshot.current_bytes;
  }
  return snapshot;
}

}  // namespace bridge
