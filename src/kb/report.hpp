#pragma once

#include <string>

#include "kb/engine.hpp"

namespace kb {

void writeReport(const std::string& path, const ReviewReport& report);
std::string renderReport(const ReviewReport& report);

}  // namespace kb
