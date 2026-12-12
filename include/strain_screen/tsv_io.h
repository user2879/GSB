#pragma once

#include "strain_screen/engine.h"

#include <string>
#include <vector>

namespace strain_screen {

struct Corpus {
    std::vector<Strain> strains;
    std::vector<TargetSet> target_sets;
    std::string strains_path;
    std::string intervals_path;
    std::string targets_path;
};

// Tab-, comma- or semicolon-separated inputs are accepted. The delimiter is
// inferred from the header. Empty strains must have an explicit row in the
// strains table. Interval coordinates are inclusive.
Corpus load_corpus(const std::string& strains_path,
                   const std::string& intervals_path,
                   const std::string& targets_path);

}  // namespace strain_screen

