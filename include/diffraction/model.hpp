#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace diffraction {

struct PeakGeometry {
  double center_bin = 0.0;
  double sigma_bins = 1.0;
  double amplitude = 1.0;
};

struct CandidateSpec {
  std::string id;
  bool geometry_present = false;
  bool geometry_valid = true;
  std::string geometry_error;
  bool explicit_profile = false;
  std::vector<double> profile;
  std::vector<PeakGeometry> peaks;
};

struct ParsedIndex {
  std::string id;
  std::size_t line_number = 0;
  std::vector<double> intensities;
  std::vector<CandidateSpec> candidates;
  double axis_start = 0.0;
  double axis_step = 1.0;
  double profile_sigma_bins = 1.0;
  double wavelength = 0.0;
  std::size_t top_k = 0;
  std::string input_error;
  std::string input_error_reason;
};

struct ScoredCandidate {
  std::string reflection_id;
  double score = 0.0;
};

struct ReferenceCandidate {
  std::string reflection_id;
  double score = 0.0;
};

struct ReferenceIndex {
  std::string index_id;
  std::vector<ReferenceCandidate> candidates;
};

bool parseIndexRecord(const class Json& root, std::size_t line_number, ParsedIndex& out,
                      std::string& error);

// Extracts an index identifier from malformed JSON without accepting the record as valid.
std::string recoverIndexId(std::string_view text);

std::string minimalErrorRecordId(std::size_t line_number);

}  // namespace diffraction
