#pragma once

#include "gsb/types.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gsb {

class BitMask {
 public:
  BitMask(uint32_t width, uint32_t height);

  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  uint64_t validPixels() const { return valid_pixels_; }
  const BBox& bbox() const { return bbox_; }

  void set(int64_t x, int64_t y);
  void line(int64_t x0, int64_t y0, int64_t x1, int64_t y1);
  MaskSummary summary() const;

 private:
  bool inBounds(int64_t x, int64_t y) const {
    return x >= 0 && y >= 0 && x < static_cast<int64_t>(width_) &&
           y < static_cast<int64_t>(height_);
  }

  uint32_t width_;
  uint32_t height_;
  std::vector<uint64_t> words_;
  uint64_t valid_pixels_ = 0;
  BBox bbox_;
};

}
