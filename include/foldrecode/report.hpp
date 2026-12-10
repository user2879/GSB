#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace foldrecode {

struct TimingSummary {
  uint64_t calls = 0;
  uint64_t median_ns = 0;
  uint64_t p95_ns = 0;
  uint64_t p99_ns = 0;
  uint64_t max_ns = 0;
  double p99_over_p95 = 0.0;
  double max_over_p95 = 0.0;
};

TimingSummary summarize_ns(std::vector<uint64_t> samples);

uint64_t current_rss_bytes();
uint64_t peak_rss_bytes();
uint64_t process_peak_rss_bytes();

std::string human_bytes(uint64_t bytes);
std::string human_ms(double ms);

}  // namespace foldrecode
