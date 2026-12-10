#include "foldrecode/report.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace foldrecode {

namespace {
uint64_t percentile_nearest_rank(const std::vector<uint64_t>& sorted, double p) {
  if (sorted.empty()) return 0;
  if (p <= 0) return sorted.front();
  if (p >= 1) return sorted.back();
  size_t rank = static_cast<size_t>(std::ceil(p * static_cast<double>(sorted.size())));
  if (rank == 0) rank = 1;
  if (rank > sorted.size()) rank = sorted.size();
  return sorted[rank - 1];
}
}  // namespace

TimingSummary summarize_ns(std::vector<uint64_t> samples) {
  TimingSummary out;
  out.calls = samples.size();
  if (samples.empty()) return out;
  std::sort(samples.begin(), samples.end());
  out.median_ns = percentile_nearest_rank(samples, 0.50);
  out.p95_ns = percentile_nearest_rank(samples, 0.95);
  out.p99_ns = percentile_nearest_rank(samples, 0.99);
  out.max_ns = samples.back();
  if (out.p95_ns) {
    out.p99_over_p95 = static_cast<double>(out.p99_ns) / out.p95_ns;
    out.max_over_p95 = static_cast<double>(out.max_ns) / out.p95_ns;
  }
  return out;
}

uint64_t current_rss_bytes() {
  std::ifstream in("/proc/self/statm");
  if (!in) return 0;
  uint64_t size_pages = 0, resident_pages = 0;
  in >> size_pages >> resident_pages;
  long page = ::sysconf(_SC_PAGESIZE);
  if (page <= 0) page = 4096;
  return resident_pages * static_cast<uint64_t>(page);
}

uint64_t peak_rss_bytes() {
  std::ifstream in("/proc/self/status");
  std::string key;
  while (in >> key) {
    if (key == "VmHWM:") {
      uint64_t kib = 0;
      in >> kib;
      return kib * 1024;
    }
    std::string rest;
    std::getline(in, rest);
  }
  return current_rss_bytes();
}

uint64_t process_peak_rss_bytes() { return peak_rss_bytes(); }

std::string human_bytes(uint64_t bytes) {
  char buf[64];
  if (bytes >= 1024ull * 1024ull) {
    std::snprintf(buf, sizeof(buf), "%.2f MiB",
                  static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024) {
    std::snprintf(buf, sizeof(buf), "%.2f KiB", static_cast<double>(bytes) / 1024.0);
  } else {
    std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
  }
  return buf;
}

std::string human_ms(double ms) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.3f ms", ms);
  return buf;
}

}  // namespace foldrecode
