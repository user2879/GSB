#pragma once

#include <functional>
#include <iosfwd>
#include <string>

#include "rainfall/estimator.hpp"

namespace rainfall {

struct RunConfig {
  std::string input_path;
  std::string output_path;   // empty means stdout
  std::string summary_path;  // empty means stdout alongside the stream header
};

// Streams the input file in arrival order, pushes every record (missing or
// not) into the estimator and writes one output row per input record.
// Returns the final summary. Throws std::runtime_error on malformed input.
Summary run_stream(const RunConfig& config);

// Input line grammar:
//   # comment
//   @standard_period <double>
//   @weight <station_id> <double>
//   <station_id> <duration> <reading> <0|1>
// A missing reading (flag 1) may use any numeric placeholder; NA is allowed.
void write_summary(std::ostream& out, const Summary& summary);

}  // namespace rainfall
