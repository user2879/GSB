#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

#include "diffraction/io.hpp"
#include "diffraction/json.hpp"
#include "diffraction/model.hpp"
#include "diffraction/scorer.hpp"

namespace {

int failures = 0;

#define REQUIRE(condition)                                                                    \
  do {                                                                                        \
    if (!(condition)) {                                                                       \
      std::cerr << __FILE__ << ':' << __LINE__ << ": requirement failed: " #condition "\n"; \
      ++failures;                                                                             \
    }                                                                                         \
  } while (false)

diffraction::ParsedIndex parseRecord(const std::string& text) {
  diffraction::Json root;
  std::string error;
  const bool parsed = diffraction::parseJson(text, root, error);
  if (!parsed) std::cerr << "JSON parse failed: " << error << " for " << text.substr(0, 200) << "\n";
  REQUIRE(parsed);
  diffraction::ParsedIndex index;
  if (parsed) {
    REQUIRE(diffraction::parseIndexRecord(root, 1, index, error));
  }
  return index;
}

std::string candidate(const std::string& id, double position, double sigma = 1.2,
                      double amplitude = 10.0) {
  return "{\"reflection_id\":\"" + id + "\",\"geometry\":{\"position\":" +
         std::to_string(position) + ",\"sigma\":" + std::to_string(sigma) +
         ",\"amplitude\":" + std::to_string(amplitude) + "}}";
}

std::string intensitiesJson(std::size_t length, double base = 0.0) {
  std::string result = "[";
  for (std::size_t i = 0; i < length; ++i) {
    if (i != 0) result.push_back(',');
    result += base == 0.0 ? "0" : std::to_string(base);
  }
  result.push_back(']');
  return result;
}

std::string patternIntensitiesJson(std::size_t length) {
  std::string result = "[";
  for (std::size_t i = 0; i < length; ++i) {
    if (i != 0) result.push_back(',');
    result += std::to_string(static_cast<double>(i % 7));
  }
  result.push_back(']');
  return result;
}

std::string makeRecord(const std::string& id, const std::string& intensities,
                       const std::vector<std::string>& candidates) {
  std::string result = "{\"index_id\":\"" + id + "\",\"intensities\":" + intensities +
                       ",\"metadata\":{\"axis_start\":0,\"axis_step\":1,"
                       "\"profile_sigma_bins\":1.2},\"candidates\":[";
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    if (i != 0) result.push_back(',');
    result += candidates[i];
  }
  result += "]}";
  return result;
}

void testAllZeroBoundary() {
  const std::string record = makeRecord(
      "zero", intensitiesJson(64, 0.0),
      {candidate("z", 10.0), candidate("a", 20.0), candidate("m", 30.0)});
  const auto index = parseRecord(record);
  const auto result = diffraction::processIndex(index, 2);
  REQUIRE(result.status == "boundary_all_zero");
  REQUIRE(result.decision == "review");
  REQUIRE(result.boundary.all_zero);
  REQUIRE(result.candidates.size() == 2);
  REQUIRE(result.candidates[0].reflection_id == "a");
  REQUIRE(result.candidates[1].reflection_id == "m");
  for (const auto& selected : result.candidates) {
    REQUIRE(std::abs(selected.score - 0.5) < 1e-15);
  }
}

void testSingleNonzeroBoundary() {
  std::string intensities = intensitiesJson(64, 0.0);
  intensities.replace(intensities.find('[') + 1, 1, "100");
  const std::string record = makeRecord(
      "single", intensities,
      {candidate("far", 50.0), candidate("near", 1.0), candidate("mid", 20.0)});
  const auto index = parseRecord(record);
  const auto result = diffraction::processIndex(index, 2);
  REQUIRE(result.status == "boundary_single_nonzero");
  REQUIRE(result.decision == "review");
  REQUIRE(result.candidates.size() == 2);
  REQUIRE(result.candidates[0].reflection_id == "near");
  REQUIRE(result.candidates[0].score < result.candidates[1].score);
}

void testRepeatedBoundary() {
  std::string intensities = "[";
  for (int i = 0; i < 64; ++i) {
    if (i != 0) intensities.push_back(',');
    intensities += (i % 2 == 0) ? "7" : "3";
  }
  intensities += "]";
  const auto index = parseRecord(makeRecord("repeat", intensities,
                                            {candidate("b", 4.0), candidate("a", 8.0)}));
  const auto result = diffraction::processIndex(index, 2);
  REQUIRE(result.status == "boundary_repeated_intensity");
  REQUIRE(result.decision == "review");
  REQUIRE(result.boundary.repeated_intensity);
}

void testInvalidInputs() {
  const auto short_index =
      parseRecord(makeRecord("short", intensitiesJson(63), {candidate("a", 1.0)}));
  const auto short_result = diffraction::processIndex(short_index, 8);
  REQUIRE(short_result.status == "invalid_length");
  REQUIRE(short_result.decision == "undeterminable");

  std::string nonfinite = intensitiesJson(64);
  nonfinite.replace(nonfinite.find('[') + 1, 1, "1e9999");
  const auto nonfinite_index =
      parseRecord(makeRecord("nonfinite", nonfinite, {candidate("a", 1.0)}));
  const auto nonfinite_result = diffraction::processIndex(nonfinite_index, 8);
  REQUIRE(nonfinite_result.status == "non_finite_intensity");

  std::string missing_geometry;
  diffraction::Json root;
  std::string error;
  REQUIRE(diffraction::parseJson(
      "{\"index_id\":\"missing\",\"intensities\":[1,2,3],\"candidates\":[{\"reflection_id\":\"a\"}]}",
      root, error));
  diffraction::ParsedIndex parsed;
  REQUIRE(!diffraction::parseIndexRecord(root, 1, parsed, error));
  REQUIRE(parsed.input_error == "missing_geometry");
  const auto missing_result = diffraction::processIndex(parsed, 8);
  REQUIRE(missing_result.status == "missing_geometry");
  REQUIRE(missing_result.decision == "undeterminable");
}

void testFastMatchesHighPrecision() {
  const std::string record = makeRecord(
      "precision", patternIntensitiesJson(512),
      {candidate("weak", 100.0, 0.8, 2.0), candidate("strong", 140.0, 2.3, 19.0),
       candidate("edge", 0.0, 1.0, 7.0), candidate("outside", 511.0, 1.1, 11.0)});
  const auto index = parseRecord(record);
  for (const auto& candidate_spec : index.candidates) {
    const double fast = diffraction::scoreCandidateFast(index, candidate_spec);
    const double precise = diffraction::scoreCandidateHighPrecision(index, candidate_spec);
    REQUIRE(std::isfinite(fast));
    REQUIRE(std::isfinite(precise));
    REQUIRE(std::abs(fast - precise) < 1e-12);
  }
}

void testDeterministicTies() {
  const std::string record = makeRecord(
      "ties", patternIntensitiesJson(128),
      {candidate("c", 10.0), candidate("a", 10.0), candidate("b", 10.0),
       candidate("d", 10.0)});
  const auto index = parseRecord(record);
  const auto first = diffraction::processIndex(index, 3);
  const auto second = diffraction::processIndex(index, 3);
  REQUIRE(first.candidates.size() == 3);
  REQUIRE(first.candidates.size() == second.candidates.size());
  for (std::size_t i = 0; i < first.candidates.size(); ++i) {
    REQUIRE(first.candidates[i].reflection_id == second.candidates[i].reflection_id);
    REQUIRE(first.candidates[i].score == second.candidates[i].score);
  }
  for (std::size_t i = 1; i < first.candidates.size(); ++i) {
    const bool ordered = first.candidates[i - 1].score < first.candidates[i].score ||
                         (first.candidates[i - 1].score == first.candidates[i].score &&
                          first.candidates[i - 1].reflection_id < first.candidates[i].reflection_id);
    REQUIRE(ordered);
  }
}

void testJsonArrayStreaming() {
  const std::string record_a =
      makeRecord("array-a", intensitiesJson(64), {candidate("a", 1.0)});
  const std::string record_b =
      makeRecord("array-b", intensitiesJson(64), {candidate("b", 2.0)});
  const auto path = std::filesystem::temp_directory_path() / "diffraction_array_test.json";
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "[\n" << record_a << ",\n" << record_b << "\n]\n";
  }
  std::vector<std::string> ids;
  std::string error;
  REQUIRE(diffraction::forEachJsonRecord(
      path.string(),
      [&](diffraction::Json&& record, std::size_t line, const std::string& parse_error) {
        REQUIRE(parse_error.empty());
        diffraction::ParsedIndex index;
        std::string record_error;
        REQUIRE(diffraction::parseIndexRecord(record, line, index, record_error));
        ids.push_back(index.id);
      },
      error));
  REQUIRE(ids.size() == 2);
  REQUIRE(ids[0] == "array-a");
  REQUIRE(ids[1] == "array-b");
  std::filesystem::remove(path);
}

void testMalformedRecordIsolation() {
  const auto path = std::filesystem::temp_directory_path() / "diffraction_bad_line_test.jsonl";
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << makeRecord("good", intensitiesJson(64), {candidate("a", 1.0)}) << "\n";
    out << "{\"index_id\":\"bad\",\"intensities\":[1,2" << "\n";
  }
  std::size_t successes = 0;
  std::size_t parse_failures = 0;
  std::string error;
  REQUIRE(diffraction::forEachJsonRecord(
      path.string(),
      [&](diffraction::Json&&, std::size_t, const std::string& parse_error) {
        if (parse_error.empty()) ++successes;
        else ++parse_failures;
      },
      error));
  REQUIRE(successes == 1);
  REQUIRE(parse_failures == 1);
  std::filesystem::remove(path);
}

void testReferenceLoading() {
  const auto path = std::filesystem::temp_directory_path() / "diffraction_reference_test.jsonl";
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "{\"index_id\":\"a\",\"candidates\":[{\"reflection_id\":\"r1\",\"score\":0.25}]}\n";
    out << "{\"index_id\":\"b\",\"candidates\":[{\"reflection_id\":\"r2\",\"score\":0.75}]}\n";
  }
  std::unordered_map<std::string, std::vector<diffraction::ReferenceCandidate>> reference;
  std::string error;
  REQUIRE(diffraction::loadReferenceFile(path.string(), reference, error));
  REQUIRE(reference.size() == 2);
  REQUIRE(reference["a"][0].reflection_id == "r1");
  REQUIRE(std::abs(reference["b"][0].score - 0.75) < 1e-15);
  std::filesystem::remove(path);
}

}  // namespace

int main() {
  testAllZeroBoundary();
  testSingleNonzeroBoundary();
  testRepeatedBoundary();
  testInvalidInputs();
  testFastMatchesHighPrecision();
  testDeterministicTies();
  testJsonArrayStreaming();
  testMalformedRecordIsolation();
  testReferenceLoading();
  if (failures != 0) {
    std::cerr << failures << " test requirement(s) failed\n";
    return 1;
  }
  std::cout << "all diffraction filter tests passed\n";
  return 0;
}
