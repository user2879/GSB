#include "diffraction/scorer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_set>
#include <utility>

namespace diffraction {

namespace {

constexpr std::size_t kMinIntensityLength = 64;
constexpr std::size_t kMaxIntensityLength = 4096;
constexpr double kGaussianSupportSigma = 8.0;

bool better(const ScoredCandidate& left, const ScoredCandidate& right) {
  if (left.score < right.score) return true;
  if (right.score < left.score) return false;
  return left.reflection_id < right.reflection_id;
}

void insertBounded(std::vector<ScoredCandidate>& selected, ScoredCandidate candidate,
                   std::size_t top_k) {
  if (top_k == 0) return;
  if (selected.size() >= top_k && !better(candidate, selected.back())) return;
  auto position = std::lower_bound(selected.begin(), selected.end(), candidate, better);
  selected.insert(position, std::move(candidate));
  if (selected.size() > top_k) selected.pop_back();
}

struct SparseProfile {
  std::vector<std::pair<std::size_t, double>> values;
  double norm_squared = 0.0;
};

bool addGaussianComponent(const CandidateSpec& candidate, const PeakGeometry& peak,
                          std::size_t length, std::vector<std::pair<std::size_t, double>>& values,
                          std::string& error) {
  (void)candidate;
  if (!std::isfinite(peak.center_bin) || !std::isfinite(peak.sigma_bins) ||
      !std::isfinite(peak.amplitude) || peak.sigma_bins <= 0.0) {
    error = "invalid Gaussian geometry";
    return false;
  }
  const double radius = std::ceil(kGaussianSupportSigma * peak.sigma_bins);
  if (!std::isfinite(radius) || radius > static_cast<double>(length + 1)) {
    const std::size_t lo = 0;
    const std::size_t hi = length;
    values.reserve(values.size() + (hi - lo));
    for (std::size_t i = lo; i < hi; ++i) {
      const double t = (static_cast<double>(i) - peak.center_bin) / peak.sigma_bins;
      const double value = peak.amplitude * std::exp(-0.5 * t * t);
      if (value != 0.0) values.emplace_back(i, value);
    }
    return true;
  }

  const double first_d = std::floor(peak.center_bin - radius);
  const double last_d = std::ceil(peak.center_bin + radius);
  if (last_d < 0.0 || first_d > static_cast<double>(length - 1)) return true;
  const std::size_t first = first_d <= 0.0 ? 0 : static_cast<std::size_t>(first_d);
  const std::size_t last = last_d >= static_cast<double>(length - 1)
                               ? length - 1
                               : static_cast<std::size_t>(last_d);
  for (std::size_t i = first; i <= last; ++i) {
    const double t = (static_cast<double>(i) - peak.center_bin) / peak.sigma_bins;
    const double value = peak.amplitude * std::exp(-0.5 * t * t);
    if (value != 0.0) values.emplace_back(i, value);
  }
  return true;
}

SparseProfile buildSparseProfile(const ParsedIndex& index, const CandidateSpec& candidate,
                                 std::string& error) {
  SparseProfile profile;
  if (candidate.explicit_profile) {
    profile.values.reserve(index.intensities.size() / 4 + 4);
    for (std::size_t i = 0; i < candidate.profile.size(); ++i) {
      const double value = candidate.profile[i];
      if (!std::isfinite(value)) {
        error = "profile contains a non-finite value";
        return profile;
      }
      if (value != 0.0) profile.values.emplace_back(i, value);
    }
  } else {
    for (const PeakGeometry& peak : candidate.peaks) {
      if (!addGaussianComponent(candidate, peak, index.intensities.size(), profile.values,
                                error)) {
        profile.values.clear();
        return profile;
      }
    }
    if (candidate.peaks.size() > 1) {
      std::sort(profile.values.begin(), profile.values.end(),
                [](const auto& left, const auto& right) { return left.first < right.first; });
      std::vector<std::pair<std::size_t, double>> merged;
      merged.reserve(profile.values.size());
      for (const auto& value : profile.values) {
        if (!merged.empty() && merged.back().first == value.first) {
          merged.back().second += value.second;
        } else {
          merged.emplace_back(value.first, value.second);
        }
      }
      profile.values.swap(merged);
    }
  }

  double norm = 0.0;
  for (const auto& value : profile.values) norm += value.second * value.second;
  profile.norm_squared = norm;
  if (!(profile.norm_squared > 0.0) || !std::isfinite(profile.norm_squared)) {
    error = "candidate profile has zero or non-finite magnitude";
    profile.values.clear();
  }
  return profile;
}

double finishScore(double intensity_norm_squared, double model_norm_squared, double dot) {
  const bool intensity_nonzero = intensity_norm_squared > 0.0;
  const double denominator = intensity_nonzero ? std::sqrt(intensity_norm_squared) *
                                                     std::sqrt(model_norm_squared)
                                               : 0.0;
  const double normalized_dot = denominator > 0.0 ? dot / denominator : 0.0;
  const double x_unit = intensity_nonzero ? 1.0 : 0.0;
  double score = 0.5 * (x_unit + 1.0 - 2.0 * normalized_dot);
  if (score < 0.0 && score > -1e-12) score = 0.0;
  if (score > 2.0) score = 2.0;
  if (!std::isfinite(score)) score = 2.0;
  return score;
}

double scoreCandidateFastWithNorm(const ParsedIndex& index, const CandidateSpec& candidate,
                                  double intensity_norm_squared) {
  if (!candidate.explicit_profile && candidate.peaks.size() == 1) {
    const PeakGeometry& peak = candidate.peaks.front();
    if (!std::isfinite(peak.center_bin) || !std::isfinite(peak.sigma_bins) ||
        !std::isfinite(peak.amplitude) || peak.sigma_bins <= 0.0) {
      return std::numeric_limits<double>::infinity();
    }
    const std::size_t length = index.intensities.size();
    const double radius = std::ceil(kGaussianSupportSigma * peak.sigma_bins);
    std::size_t first = 0;
    std::size_t last = length - 1;
    if (std::isfinite(radius) && radius <= static_cast<double>(length + 1)) {
      const double first_d = std::floor(peak.center_bin - radius);
      const double last_d = std::ceil(peak.center_bin + radius);
      if (last_d < 0.0 || first_d > static_cast<double>(length - 1)) {
        return std::numeric_limits<double>::infinity();
      }
      if (first_d > 0.0) first = static_cast<std::size_t>(first_d);
      if (last_d < static_cast<double>(length - 1)) last = static_cast<std::size_t>(last_d);
    }
    double model_norm_squared = 0.0;
    double dot = 0.0;
    for (std::size_t i = first; i <= last; ++i) {
      const double t = (static_cast<double>(i) - peak.center_bin) / peak.sigma_bins;
      const double value = peak.amplitude * std::exp(-0.5 * t * t);
      if (value == 0.0) continue;
      model_norm_squared += value * value;
      dot += index.intensities[i] * value;
    }
    if (!(model_norm_squared > 0.0) || !std::isfinite(model_norm_squared)) {
      return std::numeric_limits<double>::infinity();
    }
    return finishScore(intensity_norm_squared, model_norm_squared, dot);
  }

  std::string error;
  const SparseProfile profile = buildSparseProfile(index, candidate, error);
  if (!error.empty()) return std::numeric_limits<double>::infinity();
  double dot = 0.0;
  for (const auto& item : profile.values) {
    dot += index.intensities[item.first] * item.second;
  }
  return finishScore(intensity_norm_squared, profile.norm_squared, dot);
}

}  // namespace

BoundaryFlags detectBoundaryFlags(const std::vector<double>& intensities) {
  BoundaryFlags flags;
  std::size_t nonzero_count = 0;
  for (double value : intensities) {
    if (value != 0.0) ++nonzero_count;
  }
  flags.all_zero = nonzero_count == 0;
  flags.single_nonzero = nonzero_count == 1;

  std::unordered_set<std::uint64_t> seen;
  seen.reserve(intensities.size() * 2 + 1);
  for (double value : intensities) {
    std::uint64_t bits = 0;
    const double canonical = value == 0.0 ? 0.0 : value;
    std::memcpy(&bits, &canonical, sizeof(bits));
    if (!seen.insert(bits).second) {
      flags.repeated_intensity = true;
      break;
    }
  }
  return flags;
}

bool validateIntensityLength(std::size_t length, std::string& reason) {
  if (length < kMinIntensityLength || length > kMaxIntensityLength) {
    reason = "intensity array length " + std::to_string(length) +
             " is outside the supported range [64, 4096]";
    return false;
  }
  return true;
}

std::size_t effectiveTopK(const ParsedIndex& index, std::size_t cli_top_k) {
  std::size_t top_k = cli_top_k != 0 ? cli_top_k : index.top_k;
  if (top_k == 0) top_k = 8;
  return std::min<std::size_t>(top_k, index.candidates.size());
}

double scoreCandidateFast(const ParsedIndex& index, const CandidateSpec& candidate) {
  double intensity_norm_squared = 0.0;
  for (double value : index.intensities) intensity_norm_squared += value * value;
  return scoreCandidateFastWithNorm(index, candidate, intensity_norm_squared);
}

double scoreCandidateHighPrecision(const ParsedIndex& index, const CandidateSpec& candidate) {
  const std::size_t length = index.intensities.size();
  std::vector<long double> model(length, 0.0L);
  std::string error;

  if (candidate.explicit_profile) {
    for (std::size_t i = 0; i < length; ++i) {
      model[i] = static_cast<long double>(candidate.profile[i]);
    }
  } else {
    for (const PeakGeometry& peak : candidate.peaks) {
      const long double center = static_cast<long double>(peak.center_bin);
      const long double sigma = static_cast<long double>(peak.sigma_bins);
      const long double amplitude = static_cast<long double>(peak.amplitude);
      const double radius = std::ceil(kGaussianSupportSigma * peak.sigma_bins);
      const double first_d = std::floor(peak.center_bin - radius);
      const double last_d = std::ceil(peak.center_bin + radius);
      if (last_d < 0.0 || first_d > static_cast<double>(length - 1)) continue;
      const std::size_t first = first_d <= 0.0 ? 0 : static_cast<std::size_t>(first_d);
      const std::size_t last = last_d >= static_cast<double>(length - 1)
                                   ? length - 1
                                   : static_cast<std::size_t>(last_d);
      for (std::size_t i = first; i <= last; ++i) {
        const long double t = (static_cast<long double>(i) - center) / sigma;
        model[i] += amplitude * expl(-0.5L * t * t);
      }
    }
  }

  long double intensity_norm = 0.0L;
  long double model_norm = 0.0L;
  long double dot = 0.0L;
  for (std::size_t i = 0; i < length; ++i) {
    const long double x = static_cast<long double>(index.intensities[i]);
    intensity_norm += x * x;
    model_norm += model[i] * model[i];
    dot += x * model[i];
  }
  if (!std::isfinite(static_cast<double>(model_norm)) || !(model_norm > 0.0L)) {
    return std::numeric_limits<double>::infinity();
  }
  const long double denominator =
      intensity_norm > 0.0L ? std::sqrt(intensity_norm) * std::sqrt(model_norm) : 0.0L;
  const long double normalized_dot = denominator > 0.0L ? dot / denominator : 0.0L;
  const long double x_unit = intensity_norm > 0.0L ? 1.0L : 0.0L;
  long double score = 0.5L * (x_unit + 1.0L - 2.0L * normalized_dot);
  if (score < 0.0L && score > -1e-15L) score = 0.0L;
  if (score > 2.0L) score = 2.0L;
  return static_cast<double>(score);
}

std::vector<ScoredCandidate> scoreAndSelect(const ParsedIndex& index, std::size_t top_k,
                                            ScoreMode mode) {
  std::vector<ScoredCandidate> selected;
  selected.reserve(std::min<std::size_t>(top_k, index.candidates.size()));
  double intensity_norm_squared = 0.0;
  if (mode == ScoreMode::Fast) {
    for (double value : index.intensities) intensity_norm_squared += value * value;
  }
  for (const CandidateSpec& candidate : index.candidates) {
    const double score = mode == ScoreMode::Fast
                             ? scoreCandidateFastWithNorm(index, candidate,
                                                          intensity_norm_squared)
                             : scoreCandidateHighPrecision(index, candidate);
    if (!std::isfinite(score)) continue;
    insertBounded(selected, ScoredCandidate{candidate.id, score}, top_k);
  }
  return selected;
}

BatchIndexResult processIndex(const ParsedIndex& index, std::size_t cli_top_k,
                              ScoreMode mode) {
  BatchIndexResult result;
  result.index_id = index.id;
  result.line_number = index.line_number;
  result.intensity_length = index.intensities.size();
  result.candidate_total = index.candidates.size();

  if (!index.input_error.empty()) {
    result.status = index.input_error;
    if (result.status == "no_candidates") result.status = "no_candidates";
    result.decision = "undeterminable";
    result.reason = index.input_error_reason;
    return result;
  }

  std::string length_error;
  if (!validateIntensityLength(index.intensities.size(), length_error)) {
    result.status = "invalid_length";
    result.decision = "undeterminable";
    result.reason = length_error;
    return result;
  }

  for (double value : index.intensities) {
    if (!std::isfinite(value)) {
      result.status = "non_finite_intensity";
      result.decision = "undeterminable";
      result.reason = "intensity array contains NaN or infinity";
      return result;
    }
  }

  result.boundary = detectBoundaryFlags(index.intensities);
  result.requested_top_k = effectiveTopK(index, cli_top_k);
  result.candidates = scoreAndSelect(index, result.requested_top_k, mode);
  if (result.candidates.empty()) {
    result.status = "no_usable_geometry";
    result.decision = "undeterminable";
    result.reason = "no candidate produced a finite score";
    return result;
  }

  if (result.boundary.all_zero) {
    result.status = "boundary_all_zero";
  } else if (result.boundary.single_nonzero) {
    result.status = "boundary_single_nonzero";
  } else if (result.boundary.repeated_intensity) {
    result.status = "boundary_repeated_intensity";
  } else {
    result.status = "ok";
  }
  result.decision = (result.boundary.all_zero || result.boundary.single_nonzero ||
                     result.boundary.repeated_intensity)
                        ? "review"
                        : "usable";
  if (result.decision == "review") {
    result.reason = "boundary intensity pattern requires manual review";
  }
  return result;
}

}  // namespace diffraction
