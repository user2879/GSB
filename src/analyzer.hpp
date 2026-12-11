#pragma once

#include "common.hpp"
#include "input.hpp"
#include "options.hpp"

namespace gsb {

AnalysisResult analyze(RecordLoadResult records, const ArchiveData& archive,
                       const ConclusionData& conclusions, const Options& options);

}  // namespace gsb
