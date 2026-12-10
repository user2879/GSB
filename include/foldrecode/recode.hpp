#pragma once

#include "foldrecode/types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace foldrecode {

struct BuildError {
  bool ok = true;
  std::string code;
  std::string message;
};

struct RecoderImpl;

// Immutable, reusable lookup structure.  Build once per column and call
// apply() for every recoding pass; apply() performs no allocation and has no
// hidden per-call state.
class Recoder {
 public:
  Recoder();
  ~Recoder();
  Recoder(Recoder&&) noexcept;
  Recoder& operator=(Recoder&&) noexcept;
  Recoder(const Recoder&) = delete;
  Recoder& operator=(const Recoder&) = delete;

  static BuildError build(const ColumnSpec& spec, Recoder* out);

  // Applies the map to n codes.  src/dst may alias when the widths are equal.
  // Bytes are interpreted as little-endian unsigned integers.
  void apply(const void* src, size_t n, void* dst) const;

  // Number of bytes consumed/produced for n elements.
  size_t input_bytes(size_t n) const { return n * width_; }
  size_t output_bytes(size_t n) const { return n * out_width_; }

  uint32_t width() const { return width_; }
  uint32_t out_width() const { return out_width_; }
  MapKind kind() const { return kind_; }
  bool empty_map() const { return kind_ == MapKind::Empty; }
  bool full_identity() const { return kind_ == MapKind::Identity; }

 private:
  std::unique_ptr<RecoderImpl> impl_;
  uint32_t width_ = 0;
  uint32_t out_width_ = 0;
  MapKind kind_ = MapKind::Empty;
};

// Convenience pure-memory entry point.  Returns a BuildError when the map is
// structurally invalid.  The caller owns src/dst; no allocation is performed.
BuildError recode_column(const ColumnSpec& spec, const void* src, size_t length,
                         void* dst, MapKind* kind = nullptr);

// Reference implementation used by self-check and tests.  It deliberately uses
// a sorted map + binary search and never shares the fast lookup structures.
uint32_t reference_lookup(const std::vector<MapEntry>& sorted_mapping,
                          uint32_t code, bool* found);

}  // namespace foldrecode
