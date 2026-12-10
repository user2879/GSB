#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "diffraction/model.hpp"

namespace diffraction {

enum class ScoreMode { Fast, HighPrecision };

struct BoundaryFlags {
  bool all_zero = false;
  bool single_nonzero = false;
  bool repeated_intensity = false;
};

BoundaryFlags detectBoundaryFlags(const std::vector<double>& intensities);

struct BatchIndexResult {
  std::string index_id;
  std::string status;
  std::string decision;
  std::string reason;
  std::size_t line_number = 0;
  std::size_t intensity_length = 0;
  std::size_t candidate_total = 0;
  std::size_t requested_top_k = 0;
  BoundaryFlags boundary;
  std::vector<ScoredCandidate> candidates;
};

std::size_t effectiveTopK(const ParsedIndex& index, std::size_t cli_top_k);

std::vector<ScoredCandidate> scoreAndSelect(const ParsedIndex& index, std::size_t top_k,
                                            ScoreMode mode);

double scoreCandidateFast(const ParsedIndex& index, const CandidateSpec& candidate);

double scoreCandidateHighPrecision(const ParsedIndex& index, const CandidateSpec& candidate);

BatchIndexResult processIndex(const ParsedIndex& index, std::size_t cli_top_k,
                              ScoreMode mode = ScoreMode::Fast);

bool validateIntensityLength(std::size_t length, std::string& reason);

}  // namespace diffraction
