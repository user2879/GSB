#pragma once

#include "gsb/types.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <string>

namespace gsb {

using ReferenceMap = std::map<uint64_t, ReferenceRecord>;
using Allowlist = std::set<uint64_t>;

bool loadReferenceFile(const std::string& path, ReferenceMap& references,
                       std::string& error);
bool loadAllowlistFile(const std::string& path, Allowlist& allowlist,
                       std::string& error);
bool parseRecordState(const std::string& text, RecordState& state);

}
