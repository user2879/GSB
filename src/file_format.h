#pragma once

#include <cstdint>

namespace gsb {

#pragma pack(push, 1)
struct SpoolRecord {
    std::uint64_t tag = 0;
    std::uint16_t channel = 0;
    std::uint16_t timeout = 0;
    std::uint8_t payload_bytes = 0;
    std::uint8_t reserved[3] = {0, 0, 0};
};

struct TagOrderDisk {
    std::uint64_t tag = 0;
    std::uint32_t order = 0;
};
#pragma pack(pop)

static_assert(sizeof(SpoolRecord) == 16, "spool record layout changed");
static_assert(sizeof(TagOrderDisk) == 12, "tag index record layout changed");

constexpr const char* kSpoolRecordsName = "records.raw";
constexpr const char* kTagIndexName = "tag_index.bin";
constexpr const char* kTagIndexMetaName = "tag_index.meta";
constexpr const char* kTagChunksDirectory = "tag_chunks";

}  // namespace gsb

