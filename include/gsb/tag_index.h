#pragma once

#include <cstdint>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace gsb {

struct TagIndexMeta {
    bool affine = false;
    bool empty = true;
    std::uint64_t base_tag = 0;
    std::uint64_t min_tag = 0;
    std::uint64_t max_tag = 0;
    std::uint64_t count = 0;
    bool duplicates = false;
    std::vector<std::uint64_t> bucket_offsets;
    std::vector<std::uint64_t> bucket_counts;
};

struct TagOrderEntry {
    std::uint64_t tag = 0;
    std::uint32_t order = 0;
};

class TagIndex {
public:
    TagIndex() = default;

    // Builds the lookup index from a 16-byte record spool whose first field is
    // the u64 tag. Tags must fit in 32 bits internally for order lookup; the
    // full 64-bit tag value is preserved in the sorted index.
    bool build(const std::string& records_path, std::uint64_t record_count,
               const std::string& directory, std::string& error);

    bool load(const std::string& directory, std::string& error);
    bool lookup(std::uint64_t tag, std::uint64_t& order) const;

    const TagIndexMeta& meta() const { return meta_; }

private:
    TagIndexMeta meta_;
    std::string index_path_;
    mutable std::ifstream index_stream_;
};

}  // namespace gsb
