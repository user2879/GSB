#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "diffraction/json.hpp"
#include "diffraction/model.hpp"

namespace diffraction {

using RecordCallback =
    std::function<void(Json&& record, std::size_t ordinal, const std::string& parse_error)>;

bool forEachJsonRecord(const std::string& path, const RecordCallback& callback,
                       std::string& error);

bool loadReferenceFile(const std::string& path,
                       std::unordered_map<std::string, std::vector<ReferenceCandidate>>& out,
                       std::string& error);

bool resolveInputPath(std::string& path, std::string& error);

bool discoverReferencePath(const std::string& input_path, std::string& reference_path);

std::string escapeJsonString(std::string_view value);

std::string formatDouble(double value);

}  // namespace diffraction
