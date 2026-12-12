#include "gsb/raster.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace gsb {
namespace {

constexpr uint64_t kFnvOffset = 1469598103934665603ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;

uint64_t fnvUpdate(uint64_t value, uint64_t word) {
  for (unsigned i = 0; i < 8; ++i) {
    value ^= static_cast<uint8_t>(word >> (8u * i));
    value *= kFnvPrime;
  }
  return value;
}

bool clipLiangBarsky(long double& x0, long double& y0, long double& x1,
                     long double& y1, long double xmin, long double ymin,
                     long double xmax, long double ymax) {
  const long double dx = x1 - x0;
  const long double dy = y1 - y0;
  long double t0 = 0.0L;
  long double t1 = 1.0L;

  const auto clip = [&](long double p, long double q) {
    if (p == 0.0L) {
      return q >= 0.0L;
    }
    const long double r = q / p;
    if (p < 0.0L) {
      if (r > t1) {
        return false;
      }
      if (r > t0) {
        t0 = r;
      }
    } else {
      if (r < t0) {
        return false;
      }
      if (r < t1) {
        t1 = r;
      }
    }
    return true;
  };

  if (!clip(-dx, x0 - xmin) || !clip(dx, xmax - x0) ||
      !clip(-dy, y0 - ymin) || !clip(dy, ymax - y0)) {
    return false;
  }
  const long double nx0 = x0 + t0 * dx;
  const long double ny0 = y0 + t0 * dy;
  const long double nx1 = x0 + t1 * dx;
  const long double ny1 = y0 + t1 * dy;
  x0 = nx0;
  y0 = ny0;
  x1 = nx1;
  y1 = ny1;
  return true;
}

}

BitMask::BitMask(uint32_t width, uint32_t height)
    : width_(width),
      height_(height),
      words_((static_cast<size_t>(width) * height + 63u) / 64u, 0) {}

void BitMask::set(int64_t x, int64_t y) {
  if (!inBounds(x, y)) {
    return;
  }
  const uint64_t index = static_cast<uint64_t>(y) * width_ + static_cast<uint64_t>(x);
  const uint64_t bit = 1ull << (index & 63u);
  uint64_t& word = words_[static_cast<size_t>(index >> 6u)];
  if ((word & bit) != 0) {
    return;
  }
  word |= bit;
  ++valid_pixels_;
  if (!bbox_.valid) {
    bbox_.valid = true;
    bbox_.min_x = x;
    bbox_.min_y = y;
    bbox_.max_x = x;
    bbox_.max_y = y;
  } else {
    bbox_.min_x = std::min(bbox_.min_x, x);
    bbox_.min_y = std::min(bbox_.min_y, y);
    bbox_.max_x = std::max(bbox_.max_x, x);
    bbox_.max_y = std::max(bbox_.max_y, y);
  }
}

void BitMask::line(int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
  if (inBounds(x0, y0) && inBounds(x1, y1)) {
    const int64_t dx = std::abs(x1 - x0);
    const int64_t sx = x0 < x1 ? 1 : -1;
    const int64_t dy = -std::abs(y1 - y0);
    const int64_t sy = y0 < y1 ? 1 : -1;
    int64_t error = dx + dy;
    for (;;) {
      set(x0, y0);
      if (x0 == x1 && y0 == y1) {
        break;
      }
      const int64_t twice = error * 2;
      if (twice >= dy) {
        error += dy;
        x0 += sx;
      }
      if (twice <= dx) {
        error += dx;
        y0 += sy;
      }
    }
    return;
  }

  if (width_ == 0 || height_ == 0) {
    return;
  }
  long double left = static_cast<long double>(x0);
  long double top = static_cast<long double>(y0);
  long double right = static_cast<long double>(x1);
  long double bottom = static_cast<long double>(y1);
  const long double max_x = static_cast<long double>(width_ - 1);
  const long double max_y = static_cast<long double>(height_ - 1);
  if (!clipLiangBarsky(left, top, right, bottom, 0.0L, 0.0L, max_x, max_y)) {
    return;
  }

  const auto clampCoord = [](long double value, int64_t maximum) {
    long double rounded = std::round(value);
    rounded = std::max(0.0L, std::min(static_cast<long double>(maximum), rounded));
    return static_cast<int64_t>(rounded);
  };
  const int64_t cx0 = clampCoord(left, static_cast<int64_t>(width_ - 1));
  const int64_t cy0 = clampCoord(top, static_cast<int64_t>(height_ - 1));
  const int64_t cx1 = clampCoord(right, static_cast<int64_t>(width_ - 1));
  const int64_t cy1 = clampCoord(bottom, static_cast<int64_t>(height_ - 1));
  line(cx0, cy0, cx1, cy1);
}

MaskSummary BitMask::summary() const {
  MaskSummary result;
  result.width = width_;
  result.height = height_;
  result.valid_pixels = valid_pixels_;
  result.bbox = bbox_;
  uint64_t digest = kFnvOffset;
  digest = fnvUpdate(digest, width_);
  digest = fnvUpdate(digest, height_);
  for (uint64_t word : words_) {
    digest = fnvUpdate(digest, word);
  }
  result.digest = digest;
  return result;
}

}
