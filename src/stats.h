#pragma once

#include <cstdint>
#include <vector>

namespace ws {

// 单组 (指标编码, 采样点编码) 的流式统计累加器。
// 口径:
//   - 空值记录仅计入 null_count, 不进入 sum/mean/min/max;
//   - 截断记录仅计入 trunc_count, 不进入数值统计;
//   - 同一 (indicator, point, ts) 的重复送样仅首条生效, 其余计入 dup_count;
//   - 数值进入统计前已按 scale 归一到指标统一口径。
struct GroupStats {
  uint64_t valid_count = 0;
  uint64_t null_count = 0;
  uint64_t trunc_count = 0;
  uint64_t dup_count = 0;  // 被归并掉的重复送样记录数
  double sum = 0.0;
  double min = 0.0;
  double max = 0.0;
  bool has_value = false;

  void add(double v) {
    if (!has_value) {
      min = max = v;
      has_value = true;
    } else {
      if (v < min) min = v;
      if (v > max) max = v;
    }
    sum += v;
    ++valid_count;
  }

  double mean() const { return has_value ? sum / static_cast<double>(valid_count) : 0.0; }
};

// 64 位去重键的开放寻址哈希集合: 线性探测, 负载因子超过 0.5 时倍增扩容。
// 键布局: indicator(16) | point(16) | ts(32)。
class DedupSet {
 public:
  static constexpr uint64_t kEmpty = ~0ull;

  explicit DedupSet(uint64_t expected_keys) {
    uint64_t cap = 16;
    while (cap < expected_keys * 2) cap <<= 1;
    slots_.assign(cap, kEmpty);
    mask_ = cap - 1;
  }

  // 返回 true 表示新键(已插入); false 表示键已存在。
  bool insert(uint64_t key) {
    if ((size_ + 1) * 2 > slots_.size()) grow();
    uint64_t i = hash(key) & mask_;
    while (slots_[i] != kEmpty) {
      if (slots_[i] == key) return false;
      i = (i + 1) & mask_;
    }
    slots_[i] = key;
    ++size_;
    return true;
  }

  uint64_t size() const { return size_; }
  uint64_t memory_bytes() const { return slots_.size() * sizeof(uint64_t); }

 private:
  static uint64_t hash(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
  }

  void grow() {
    std::vector<uint64_t> old;
    old.swap(slots_);
    slots_.assign(old.size() * 2, kEmpty);
    mask_ = slots_.size() - 1;
    for (uint64_t k : old) {
      if (k == kEmpty) continue;
      uint64_t i = hash(k) & mask_;
      while (slots_[i] != kEmpty) i = (i + 1) & mask_;
      slots_[i] = k;
    }
  }

  std::vector<uint64_t> slots_;
  uint64_t mask_ = 0;
  uint64_t size_ = 0;
};

inline uint64_t make_dedup_key(uint32_t indicator, uint32_t point, uint32_t ts) {
  return (static_cast<uint64_t>(indicator & 0xFFFFu) << 48) |
         (static_cast<uint64_t>(point & 0xFFFFu) << 32) | ts;
}

inline uint64_t make_group_key(uint32_t indicator, uint32_t point) {
  return (static_cast<uint64_t>(indicator) << 32) | point;
}

}  // namespace ws
