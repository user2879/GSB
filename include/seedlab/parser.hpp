#pragma once

#include "seedlab/types.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace seedlab {

std::string normalize_key(std::string key);
std::string trim_copy(const std::string& text);
std::string csv_escape(const std::string& value);

bool is_reference_path(const std::filesystem::path& path);

struct DiscoveredInputs {
  std::vector<std::filesystem::path> observations;
  std::vector<std::filesystem::path> references;
};

DiscoveredInputs discover_inputs(
    const std::vector<std::filesystem::path>& inputs,
    const std::vector<std::filesystem::path>& explicit_references = {});

LoadedData load_data(const std::vector<std::filesystem::path>& observation_paths,
                     const std::vector<std::filesystem::path>& reference_paths);

// Exposed for unit tests.
Observation observation_from_kv(const std::map<std::string, std::string>& kv,
                                  const std::string& source, int line);
ReferenceValue reference_from_kv(const std::map<std::string, std::string>& kv,
                                 const std::string& source, int line);

}  // namespace seedlab
