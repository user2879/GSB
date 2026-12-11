#ifndef BITPLANE_DESCRIPTOR_H
#define BITPLANE_DESCRIPTOR_H

#include <stdexcept>
#include <string>

#include "bitplane/types.h"

namespace bitplane {

class DescriptorError : public std::runtime_error {
public:
    explicit DescriptorError(const std::string& message)
        : std::runtime_error(message) {}
};

// Parses the line-oriented batch descriptor text format:
//
//   # comment
//   record_count <n>
//   fields <w0> <w1> ...
//   source_order LSB_FIRST|MSB_FIRST
//   target_order LSB_FIRST|MSB_FIRST
//   plane_count <p>
//   layout <id> <w0> <w1> ...     (optional, repeatable; per-record override)
//
// Throws DescriptorError for structural violations (bad numbers, field count
// outside 4..32, width outside 1..24, plane_count mismatch, ...).
BatchDescriptor load_descriptor(const std::string& path);

// Serializes the descriptor back into the text format above.
std::string serialize_descriptor(const BatchDescriptor& descriptor);

}  // namespace bitplane

#endif
