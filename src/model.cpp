#include "diffraction/model.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string_view>
#include <unordered_set>

#include "diffraction/json.hpp"

namespace diffraction {

namespace {

const Json* findAny(const Json& object, std::initializer_list<std::string_view> keys) {
  for (std::string_view key : keys) {
    if (const Json* value = object.find(key)) return value;
  }
  return nullptr;
}

bool asString(const Json& value, std::string& out) {
  if (!value.isString()) return false;
  out = value.string;
  return true;
}

bool asDouble(const Json& value, double& out) {
  if (!value.isNumber()) return false;
  out = value.number;
  return true;
}

bool findDouble(const Json& object, std::initializer_list<std::string_view> keys, double& out) {
  const Json* value = findAny(object, keys);
  return value != nullptr && asDouble(*value, out);
}

bool finitePositive(double value) { return std::isfinite(value) && value > 0.0; }

bool parseProfileArray(const Json& value, std::vector<double>& out, std::string& error) {
  if (!value.isArray()) {
    error = "profile must be an array";
    return false;
  }
  out.clear();
  out.reserve(value.array.size());
  for (const Json& item : value.array) {
    if (!item.isNumber()) {
      error = "profile contains a non-number";
      return false;
    }
    out.push_back(item.number);
  }
  return true;
}

bool parseCompactGeometryArray(const Json& value, const ParsedIndex& index,
                               CandidateSpec& candidate) {
  if (value.array.size() < 3) return false;
  PeakGeometry peak;
  if (!value.array[0].isNumber() || !value.array[1].isNumber() ||
      !value.array[2].isNumber()) {
    return false;
  }
  const double position = value.array[0].number;
  peak.sigma_bins = value.array[1].number;
  peak.amplitude = value.array[2].number;
  peak.center_bin = (position - index.axis_start) / index.axis_step;
  if (!std::isfinite(peak.center_bin) || !finitePositive(peak.sigma_bins) ||
      !std::isfinite(peak.amplitude)) {
    candidate.geometry_valid = false;
    candidate.geometry_error = "invalid compact geometry values";
    return true;
  }
  candidate.peaks.push_back(peak);
  return true;
}

bool parsePeakObject(const Json& object, const ParsedIndex& index, PeakGeometry& peak,
                     std::string& error) {
  double position = 0.0;
  bool have_position = findDouble(object, {"position", "center", "two_theta", "2theta",
                                           "two_theta_deg", "angle", "x", "bin"},
                                  position);
  bool position_is_bin = object.find("bin") != nullptr;
  if (!have_position) {
    double d_spacing = 0.0;
    if (findDouble(object, {"d_spacing", "dspace", "d"}, d_spacing) &&
        finitePositive(index.wavelength) && finitePositive(d_spacing)) {
      const double ratio = index.wavelength / (2.0 * d_spacing);
      if (ratio > 0.0 && ratio <= 1.0) {
        position = 2.0 * std::asin(ratio) * (180.0 / 3.1415926535897932384626433832795);
        have_position = true;
        position_is_bin = false;
      }
    }
  }
  if (!have_position) {
    error = "missing reflection position or profile";
    return false;
  }

  double sigma = index.profile_sigma_bins;
  if (findDouble(object, {"sigma", "sigma_bins", "width", "profile_sigma"}, sigma)) {
    // Value already represents bins.
  } else {
    double fwhm = 0.0;
    if (findDouble(object, {"fwhm", "fwhm_bins"}, fwhm)) {
      sigma = fwhm / 2.3548200450309493820231386529194;
    }
  }
  if (!finitePositive(sigma)) {
    error = "reflection width must be finite and positive";
    return false;
  }

  double amplitude = 1.0;
  findDouble(object, {"amplitude", "intensity", "relative_intensity", "structure_factor",
                      "multiplicity", "weight", "i"},
             amplitude);
  if (!std::isfinite(amplitude)) {
    error = "reflection amplitude must be finite";
    return false;
  }

  peak.center_bin = position_is_bin ? position : (position - index.axis_start) / index.axis_step;
  peak.sigma_bins = sigma;
  peak.amplitude = amplitude;
  if (!std::isfinite(peak.center_bin)) {
    error = "reflection position is not finite";
    return false;
  }
  return true;
}

bool parseCandidate(const Json& candidate_json, const ParsedIndex& index,
                    CandidateSpec& candidate, std::string& error) {
  const Json* id_value = findAny(candidate_json, {"reflection_id", "candidate_id", "id", "hkl"});
  if (id_value == nullptr || !asString(*id_value, candidate.id) || candidate.id.empty()) {
    error = "candidate reflection identifier is missing or empty";
    return false;
  }

  const Json* profile_value = candidate_json.find("profile");
  const Json* geometry_value = candidate_json.find("geometry");
  const Json* params_value = candidate_json.find("params");
  const Json* geometry = geometry_value != nullptr ? geometry_value : params_value;

  if (profile_value != nullptr) {
    candidate.geometry_present = true;
    candidate.explicit_profile = true;
    if (!parseProfileArray(*profile_value, candidate.profile, error)) return false;
  }

  if (geometry != nullptr) {
    candidate.geometry_present = true;
    if (geometry->isArray()) {
      if (!candidate.explicit_profile && geometry->array.size() == index.intensities.size()) {
        candidate.explicit_profile = true;
        if (!parseProfileArray(*geometry, candidate.profile, error)) return false;
      } else if (!parseCompactGeometryArray(*geometry, index, candidate)) {
        candidate.geometry_valid = false;
        candidate.geometry_error = "geometry array must be [position, sigma_bins, amplitude]";
      }
    } else if (geometry->isObject()) {
      const Json* peaks_value = geometry->find("peaks");
      if (peaks_value != nullptr) {
        if (!peaks_value->isArray() || peaks_value->array.empty()) {
          candidate.geometry_valid = false;
          candidate.geometry_error = "peaks must be a non-empty array";
        } else {
          for (const Json& peak_json : peaks_value->array) {
            if (!peak_json.isObject()) {
              candidate.geometry_valid = false;
              candidate.geometry_error = "a peak geometry is not an object";
              break;
            }
            PeakGeometry peak;
            std::string peak_error;
            if (!parsePeakObject(peak_json, index, peak, peak_error)) {
              candidate.geometry_valid = false;
              candidate.geometry_error = peak_error;
              break;
            }
            candidate.peaks.push_back(peak);
          }
        }
      } else {
        const Json* profile_inside = geometry->find("profile");
        if (profile_inside != nullptr) {
          candidate.explicit_profile = true;
          if (!parseProfileArray(*profile_inside, candidate.profile, error)) return false;
        } else {
          PeakGeometry peak;
          std::string peak_error;
          if (!parsePeakObject(*geometry, index, peak, peak_error)) {
            candidate.geometry_valid = false;
            candidate.geometry_error = peak_error;
          } else {
            candidate.peaks.push_back(peak);
          }
        }
      }
    } else {
      candidate.geometry_valid = false;
      candidate.geometry_error = "geometry must be an object or array";
    }
  } else {
    const Json* direct_profile = candidate_json.find("template");
    if (direct_profile != nullptr) {
      candidate.geometry_present = true;
      candidate.explicit_profile = true;
      if (!parseProfileArray(*direct_profile, candidate.profile, error)) return false;
    } else if (candidate_json.isObject() &&
               (candidate_json.find("position") != nullptr ||
                candidate_json.find("center") != nullptr ||
                candidate_json.find("bin") != nullptr)) {
      candidate.geometry_present = true;
      PeakGeometry peak;
      std::string peak_error;
      if (!parsePeakObject(candidate_json, index, peak, peak_error)) {
        candidate.geometry_valid = false;
        candidate.geometry_error = peak_error;
      } else {
        candidate.peaks.push_back(peak);
      }
    }
  }

  if (!candidate.geometry_present) {
    candidate.geometry_valid = false;
    candidate.geometry_error = "candidate geometry is missing";
    return false;
  }
  if (!candidate.geometry_valid) return false;

  if (candidate.explicit_profile) {
    if (candidate.profile.size() != index.intensities.size()) {
      candidate.geometry_valid = false;
      candidate.geometry_error = "explicit profile length does not match intensity length";
      return false;
    }
    bool all_zero = true;
    for (double value : candidate.profile) {
      if (!std::isfinite(value)) {
        candidate.geometry_valid = false;
        candidate.geometry_error = "profile contains a non-finite value";
        return false;
      }
      if (value != 0.0) all_zero = false;
    }
    if (all_zero) {
      candidate.geometry_valid = false;
      candidate.geometry_error = "profile is identically zero";
      return false;
    }
  } else if (candidate.peaks.empty()) {
    candidate.geometry_valid = false;
    candidate.geometry_error = "candidate has no usable geometry";
    return false;
  }
  return true;
}

bool parseTopK(const Json& object, const Json& metadata, std::size_t& top_k,
               std::string& error) {
  const Json* value = object.find("top_k");
  if (value == nullptr) value = object.find("topK");
  if (value == nullptr) value = metadata.find("top_k");
  if (value == nullptr) value = metadata.find("topK");
  if (value == nullptr) return true;
  if (!value->isNumber() || value->number < 1.0 || value->number > 1'000'000.0 ||
      std::floor(value->number) != value->number) {
    error = "top_k must be a positive integer";
    return false;
  }
  top_k = static_cast<std::size_t>(value->number);
  return true;
}

}  // namespace

bool parseIndexRecord(const Json& root, std::size_t line_number, ParsedIndex& out,
                      std::string& error) {
  (void)error;
  out = ParsedIndex{};
  out.line_number = line_number;
  if (!root.isObject()) {
    out.input_error = "invalid_json";
    out.input_error_reason = "record must be a JSON object";
    return false;
  }

  const Json* id_value = findAny(root, {"index_id", "indexId", "sample_id", "id"});
  if (id_value == nullptr || !asString(*id_value, out.id) || out.id.empty()) {
    out.input_error = "invalid_index_id";
    out.input_error_reason = "index_id is missing or empty";
    return false;
  }

  const Json* intensities = findAny(root, {"intensities", "intensity", "values", "y"});
  if (intensities == nullptr || !intensities->isArray()) {
    out.input_error = "invalid_intensities";
    out.input_error_reason = "intensities must be an array";
    return false;
  }
  out.intensities.reserve(intensities->array.size());
  for (const Json& item : intensities->array) {
    if (!item.isNumber()) {
      out.input_error = "invalid_intensities";
      out.input_error_reason = "intensity array contains a non-number";
      return false;
    }
    out.intensities.push_back(item.number);
  }

  const Json* metadata_value = findAny(root, {"metadata", "meta"});
  Json empty_metadata;
  empty_metadata.type = Json::Type::Object;
  const Json& metadata = metadata_value != nullptr && metadata_value->isObject()
                             ? *metadata_value
                             : empty_metadata;
  if (metadata_value != nullptr && !metadata_value->isObject()) {
    out.input_error = "invalid_metadata";
    out.input_error_reason = "metadata must be an object";
    return false;
  }

  std::string top_k_error;
  if (!parseTopK(root, metadata, out.top_k, top_k_error)) {
    out.input_error = "invalid_metadata";
    out.input_error_reason = top_k_error;
    return false;
  }

  if (findDouble(metadata, {"axis_start", "x_start", "start", "two_theta_start",
                            "twotheta_start", "x0"},
                 out.axis_start) &&
      !std::isfinite(out.axis_start)) {
    out.input_error = "invalid_metadata";
    out.input_error_reason = "axis_start must be finite";
    return false;
  }
  if (findDouble(metadata, {"axis_step", "x_step", "step", "two_theta_step",
                            "twotheta_step", "dx"},
                 out.axis_step) &&
      !finitePositive(out.axis_step)) {
    out.input_error = "invalid_metadata";
    out.input_error_reason = "axis_step must be finite and positive";
    return false;
  }
  if (findDouble(metadata, {"profile_sigma_bins", "sigma_bins", "profile_sigma"},
                 out.profile_sigma_bins) &&
      !finitePositive(out.profile_sigma_bins)) {
    out.input_error = "invalid_metadata";
    out.input_error_reason = "profile_sigma_bins must be finite and positive";
    return false;
  }
  if (findDouble(metadata, {"wavelength", "lambda"}, out.wavelength) &&
      !finitePositive(out.wavelength)) {
    out.input_error = "invalid_metadata";
    out.input_error_reason = "wavelength must be finite and positive";
    return false;
  }

  const Json* candidates = findAny(root, {"candidates", "reflections", "candidate_reflections"});
  if (candidates == nullptr || !candidates->isArray()) {
    out.input_error = "invalid_candidates";
    out.input_error_reason = "candidates must be an array";
    return false;
  }
  if (candidates->array.empty()) {
    out.input_error = "no_candidates";
    out.input_error_reason = "candidate reflection list is empty";
    return false;
  }

  out.candidates.reserve(candidates->array.size());
  std::unordered_set<std::string> seen_ids;
  seen_ids.reserve(candidates->array.size() * 2 + 1);
  for (const Json& candidate_json : candidates->array) {
    if (!candidate_json.isObject()) {
      out.input_error = "invalid_candidate";
      out.input_error_reason = "candidate entry must be an object";
      return false;
    }
    CandidateSpec candidate;
    std::string candidate_error;
    const bool parsed = parseCandidate(candidate_json, out, candidate, candidate_error);
    if (!parsed) {
      out.input_error_reason = candidate_error.empty() ? candidate.geometry_error : candidate_error;
      const bool missing = !candidate.geometry_present ||
                           out.input_error_reason.find("missing") != std::string::npos;
      out.input_error = missing ? "missing_geometry" : "invalid_geometry";
      out.candidates.clear();
      return false;
    }
    if (!seen_ids.insert(candidate.id).second) {
      out.input_error = "duplicate_candidate_id";
      out.input_error_reason = "candidate reflection identifier is duplicated: " + candidate.id;
      out.candidates.clear();
      return false;
    }
    out.candidates.push_back(std::move(candidate));
  }
  return true;
}

std::string recoverIndexId(std::string_view text) {
  static constexpr std::string_view keys[] = {"\"index_id\"", "\"indexId\"", "\"sample_id\"",
                                             "\"id\""};
  for (std::string_view key : keys) {
    std::size_t pos = text.find(key);
    while (pos != std::string_view::npos) {
      pos = text.find(':', pos + key.size());
      if (pos == std::string_view::npos) break;
      ++pos;
      while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) ++pos;
      if (pos >= text.size() || text[pos] != '"') {
        pos = text.find(key, pos);
        continue;
      }
      ++pos;
      std::string value;
      while (pos < text.size()) {
        char ch = text[pos++];
        if (ch == '"') return value;
        if (ch == '\\' && pos < text.size()) {
          const char esc = text[pos++];
          switch (esc) {
            case 'n': value.push_back('\n'); break;
            case 'r': value.push_back('\r'); break;
            case 't': value.push_back('\t'); break;
            case 'b': value.push_back('\b'); break;
            case 'f': value.push_back('\f'); break;
            default: value.push_back(esc); break;
          }
        } else {
          value.push_back(ch);
        }
      }
      return value;
    }
  }
  return {};
}

std::string minimalErrorRecordId(std::size_t line_number) {
  return "__malformed_line_" + std::to_string(line_number);
}

}  // namespace diffraction
