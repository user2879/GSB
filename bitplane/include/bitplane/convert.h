#ifndef BITPLANE_CONVERT_H
#define BITPLANE_CONVERT_H

#include <string>

#include "bitplane/types.h"

namespace bitplane {

struct OutputPaths {
    std::string planes_path;    // plane-major packed bytes
    std::string gathered_path;  // canonical bit stream, packed bytes
    std::string status_path;    // one status byte per record
    std::string summary_path;   // JSON layout composition summary
};

// End-to-end batch conversion. Reads the framed encoded-word file, converts
// every record, writes the four outputs when options.write_outputs is set and
// returns the full in-memory result needed for random-access retrieval.
//
// The encoded file holds one fixed-size frame per record:
//   byte 0: word width code (1=8, 2=16, 4=32, 8=64)
//   byte 1: layout selector (0 = base layout, k = alternate layout k-1)
//   bytes 2..: ceil(plane_count/8) packed payload bytes, canonical
//              transmission bits packed per source_order.
BatchResult convert_batch(const BatchDescriptor& descriptor,
                          const std::string& encoded_path,
                          const OutputPaths& paths,
                          const ConvertOptions& options = {});

// Process peak resident set size in bytes (Linux /proc/self/status VmHWM).
size_t current_peak_rss_bytes();

}  // namespace bitplane

#endif
