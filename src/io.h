#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "engine.h"
#include "types.h"

namespace bike {

struct LoadedInputs {
    std::vector<Record> records;
    std::vector<Query> queries;
    int64_t default_capacity = 40;
};

LoadedInputs load_inputs(const std::string& record_path,
                         const std::string& query_path);

// Render the complete deterministic batch report.
std::string render_report(const Engine& engine);

// Stream the same report without holding it all in memory.
void write_report(const Engine& engine, std::ostream& out);

// Compare a rendered report against an independent accounting file.
struct VerifyStats {
    size_t checked_lines = 0;
    size_t mismatch_lines = 0;
    size_t checked_queries = 0;
    size_t mismatch_queries = 0;
    bool ok() const { return mismatch_lines == 0 && mismatch_queries == 0; }
};
VerifyStats verify_report(const std::string& rendered,
                          const std::string& expected_path);

} // namespace bike
