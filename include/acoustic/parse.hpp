#pragma once

#include <string>
#include <vector>

#include "acoustic/common.hpp"

namespace acoustic {

struct ArchiveState {
  std::string label;
  double share = 0.0;  // Fraction in [0, 1].
};

struct Archive {
  std::vector<ArchiveState> states;
  std::vector<std::string> labels;
  std::vector<double> shares;
  bool valid = false;
  std::string error;

  int stateId(const std::string& label) const;
};

struct DurationParse {
  bool ok = false;
  bool missing = false;
  double value = 0.0;  // Numeric value in the file's duration unit.
  std::string unit;    // "s", "ms", "us", or "" when no suffix is present.
};

struct TimeParse {
  bool ok = false;
  double seconds = 0.0;
};

bool parseArchiveFile(const std::string& path, Archive& archive);
DurationParse parseDurationToken(const std::string& token,
                                 const std::string& forcedUnit = "auto");
TimeParse parseTimeToken(const std::string& token);

// Parse a query time supplied on the command line or in a query file.
TimeParse parseQueryTime(const std::string& token);

bool looksLikeAnomalyState(const std::string& label,
                            const std::vector<std::string>& explicitLabels);

}  // namespace acoustic
