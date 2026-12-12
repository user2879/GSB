#pragma once
#include "common.h"
#include "dataset.h"
#include "distance.h"
#include <algorithm>

namespace knn {

struct Neighbor {
  i64 dist_full;
  i64 dist_proj;
  i32 id;
};

// Deterministic fixed-capacity best-first list, kept sorted ascending by
// (dist_full, id). The last element is the current worst. The result depends
// only on the set of inserted points, never on insertion / batch merge order.
class TopK {
 public:
  explicit TopK(int capacity = TOP_K) : cap_(capacity) { items_.reserve(capacity + 1); }

  int size() const { return static_cast<int>(items_.size()); }
  const Neighbor& worst() const { return items_.back(); }

  static bool less_than(const Neighbor& a, const Neighbor& b) {
    if (a.dist_full != b.dist_full) return a.dist_full < b.dist_full;
    return a.id < b.id;
  }

  bool better(const Neighbor& candidate) const {
    if (size() < cap_) return true;
    return less_than(candidate, worst());
  }

  void insert(Neighbor candidate) {
    int pos = size();
    while (pos > 0 && less_than(candidate, items_[pos - 1])) --pos;
    items_.insert(items_.begin() + pos, candidate);
    if (size() > cap_) items_.pop_back();
  }

  // Returns best-first (smallest distance, then smallest id).
  std::vector<Neighbor> sorted() const { return items_; }

 private:
  int cap_;
  std::vector<Neighbor> items_;
};

inline std::vector<i32> project_query(const i32* q32, const Projection& proj) {
  std::vector<i16> q16(DIM_FULL);
  bool fits16 = true;
  for (int d = 0; d < DIM_FULL; ++d) {
    if (q32[d] < -32768 || q32[d] > 32767) fits16 = false;
    q16[d] = static_cast<i16>(q32[d]);
  }
  std::vector<i32> out(DIM_PROJ);
  for (int r = 0; r < DIM_PROJ; ++r) {
    const i16* w = proj.weights.data() + static_cast<size_t>(r) * DIM_FULL;
    i64 v = (fits16 && proj.all_i16)
                ? dot_i16(q16.data(), w, DIM_FULL)
                : dot_scalar_i32(q32, w, DIM_FULL);
    out[r] = static_cast<i32>(v / proj.scale);
  }
  return out;
}

// Concordance over a best-first neighbor list. Pairs with equal full distance
// are excluded from the denominator because full 256-D distance is the final
// authority and cannot define an ordering for ties.
inline double ordering_concordance(const std::vector<Neighbor>& nb) {
  i64 concordant = 0;
  i64 comparable = 0;
  for (size_t i = 0; i < nb.size(); ++i) {
    for (size_t j = i + 1; j < nb.size(); ++j) {
      if (nb[i].dist_full == nb[j].dist_full) continue;
      ++comparable;
      i64 da = nb[i].dist_full - nb[j].dist_full;
      i64 dp = nb[i].dist_proj - nb[j].dist_proj;
      if (da * dp > 0) ++concordant;
    }
  }
  return comparable == 0 ? 1.0 : static_cast<double>(concordant) / comparable;
}

inline void save_result_binary(const std::string& path, int q,
                               const std::vector<std::vector<Neighbor>>& all) {
  std::ofstream os;
  open_out(os, path);
  write_magic(os, "KNNR");
  write_u32(os, static_cast<u32>(q));
  write_u32(os, TOP_K);
  for (int qi = 0; qi < q; ++qi) {
    const auto& nb = all[qi];
    if (static_cast<int>(nb.size()) != TOP_K)
      throw std::runtime_error("neighbor list must contain exactly TOP_K rows");
    for (const auto& x : nb) {
      write_i64(os, x.dist_full);
      write_i64(os, x.dist_proj);
      write_i32(os, x.id);
    }
  }
}

inline std::vector<std::vector<Neighbor>> load_result_binary(const std::string& path, int& qout) {
  std::ifstream is;
  open_in(is, path);
  read_magic(is, "KNNR");
  u32 q = read_u32(is);
  u32 k = read_u32(is);
  if (k != TOP_K) throw std::runtime_error("unexpected K in result file");
  qout = static_cast<int>(q);
  std::vector<std::vector<Neighbor>> out(q);
  for (u32 qi = 0; qi < q; ++qi) {
    out[qi].resize(TOP_K);
    for (int j = 0; j < TOP_K; ++j) {
      out[qi][j].dist_full = read_i64(is);
      out[qi][j].dist_proj = read_i64(is);
      out[qi][j].id = read_i32(is);
    }
  }
  return out;
}

}  // namespace knn
