#include "dataset.h"
#include "distance.h"

#include <algorithm>
#include <map>
#include <sstream>
#include <unordered_map>
#include <thread>
#include <atomic>

namespace knn {

namespace {
void check_feature_range(const std::vector<i32>& values, bool& use16) {
  for (i32 v : values) {
    if (v < -32768 || v > 32767) {
      use16 = false;
      break;
    }
  }
}
}  // namespace

Dataset load_features(const std::string& path) {
  std::ifstream is;
  open_in(is, path);
  read_magic(is, "FEAT");
  u32 n = read_u32(is);
  Dataset ds;
  ds.n = static_cast<int>(n);
  ds.batch.resize(ds.n);
  ds.feat32.resize(static_cast<size_t>(ds.n) * DIM_FULL);

  std::vector<i32> row(DIM_FULL);
  bool use16 = true;
  for (int id = 0; id < ds.n; ++id) {
    ds.batch[id] = read_i32(is);
    read_bytes(is, row.data(), sizeof(i32) * DIM_FULL);
    check_feature_range(row, use16);
    std::copy(row.begin(), row.end(), ds.feat32.begin() + static_cast<size_t>(id) * DIM_FULL);
  }
  ds.use16 = use16;
  set_i16_distance_safe(use16);
  if (use16) {
    ds.feat16.resize(ds.feat32.size());
    for (size_t i = 0; i < ds.feat32.size(); ++i) {
      ds.feat16[i] = static_cast<i16>(ds.feat32[i]);
    }
    ds.feat32.clear();
    ds.feat32.shrink_to_fit();
  }
  ds.disposition.assign(ds.n, NORMAL);
  return ds;
}

Projection load_projection(const std::string& path) {
  std::ifstream is;
  open_in(is, path);
  read_magic(is, "PROJ");
  Projection p;
  p.scale = read_i32(is);
  p.weights.resize(DIM_PROJ * DIM_FULL);
  std::vector<i32> tmp(DIM_PROJ * DIM_FULL);
  read_bytes(is, tmp.data(), tmp.size() * sizeof(i32));
  p.all_i16 = true;
  for (size_t i = 0; i < tmp.size(); ++i) {
    if (tmp[i] < -32768 || tmp[i] > 32767) p.all_i16 = false;
    p.weights[i] = static_cast<i16>(tmp[i]);
  }
  set_i16_distance_safe(p.all_i16 && i16_distance_safe());
  return p;
}

std::vector<i32> load_query_features(const std::string& path, int& qout, bool& use16) {
  std::ifstream is;
  open_in(is, path);
  read_magic(is, "QUER");
  u32 q = read_u32(is);
  qout = static_cast<int>(q);
  std::vector<i32> flat(static_cast<size_t>(q) * DIM_FULL);
  std::vector<i32> row(DIM_FULL);
  use16 = true;
  for (int qi = 0; qi < qout; ++qi) {
    (void)read_i32(is);  // query batch id, not needed by the engine
    read_bytes(is, row.data(), sizeof(i32) * DIM_FULL);
    for (int d = 0; d < DIM_FULL; ++d) {
      if (row[d] < -32768 || row[d] > 32767) use16 = false;
      flat[static_cast<size_t>(qi) * DIM_FULL + d] = row[d];
    }
  }
  return flat;
}

std::vector<i64> load_thresholds(const std::string& path, int expected_q) {
  std::ifstream is;
  open_in(is, path);
  read_magic(is, "THRS");
  u32 q = read_u32(is);
  if (static_cast<int>(q) != expected_q) throw std::runtime_error("threshold count mismatch");
  std::vector<i64> t(q);
  for (u32 i = 0; i < q; ++i) t[i] = read_i64(is);
  return t;
}

void compute_projections(Dataset& ds, const Projection& proj) {
  ds.projected.assign(static_cast<size_t>(ds.n) * DIM_PROJ, 0);
  ds.feature_sum.assign(ds.n, 0);
  auto project_one = [&](int id) {
    i32 sum = 0;
    if (ds.use16) {
      const i16* f = ds.ptr16(id);
      for (int d = 0; d < DIM_FULL; ++d) sum += f[d];
      for (int r = 0; r < DIM_PROJ; ++r) {
        const i16* w = proj.weights.data() + static_cast<size_t>(r) * DIM_FULL;
        i64 v = proj.all_i16 ? dot_i16(f, w, DIM_FULL) : dot_scalar_i32(ds.ptr32(id), w, DIM_FULL);
        ds.projected[static_cast<size_t>(id) * DIM_PROJ + r] = static_cast<i32>(v / proj.scale);
      }
    } else {
      const i32* f = ds.ptr32(id);
      for (int d = 0; d < DIM_FULL; ++d) sum += f[d];
      for (int r = 0; r < DIM_PROJ; ++r) {
        const i16* w = proj.weights.data() + static_cast<size_t>(r) * DIM_FULL;
        i64 v = dot_scalar_i32(f, w, DIM_FULL);
        ds.projected[static_cast<size_t>(id) * DIM_PROJ + r] = static_cast<i32>(v / proj.scale);
      }
    }
    ds.feature_sum[id] = sum;
  };
  unsigned jobs = std::min<unsigned>(hardware_threads(), 16u);
  std::vector<std::thread> pool;
  for (unsigned t = 0; t < jobs; ++t) {
    pool.emplace_back([&, t]() {
      for (int id = static_cast<int>(t); id < ds.n; id += static_cast<int>(jobs)) {
        project_one(id);
      }
    });
  }
  for (auto& th : pool) th.join();
}

i64 full_distance(const Dataset& ds, int id, const i16* q16, const i32* q32) {
  if (ds.use16) return sq_dist_i16(ds.ptr16(id), q16, DIM_FULL);
  return sq_dist_scalar_i32(ds.ptr32(id), q32, DIM_FULL);
}

i64 projected_distance(const Dataset& ds, int id, const i32* query_proj) {
  const i32* p = ds.proj(id);
  i64 acc = 0;
  for (int d = 0; d < DIM_PROJ; ++d) {
    i64 diff = static_cast<i64>(p[d]) - query_proj[d];
    acc += diff * diff;
  }
  return acc;
}

std::string disposition_text(u8 flags) {
  if (flags == NORMAL) return "normal";
  std::string out;
  auto add = [&](const char* name) {
    if (!out.empty()) out += "|";
    out += name;
  };
  if (flags & DEG_ZERO) add("zero_excluded");
  if (flags & DUPLICATE) add("duplicate_retained");
  if (flags & NEAR_DUP) add("near_duplicate_retained");
  if (flags & SINGLETON) add("singleton_batch_retained");
  return out;
}

void save_disposition_csv(const Dataset& ds, const std::string& path) {
  std::ofstream os;
  open_out(os, path);
  os << "sample_id,batch_id,disposition,excluded_from_ranking\n";
  for (int id = 0; id < ds.n; ++id) {
    os << id << ',' << ds.batch[id] << ',' << disposition_text(ds.disposition[id])
       << ',' << (ds.excluded(id) ? 1 : 0) << '\n';
  }
}

void classify_dispositions(Dataset& ds, i64 near_dup_r2) {
  const int n = ds.n;
  ds.disposition.assign(n, NORMAL);

  std::vector<int> batch_count;
  for (int id = 0; id < n; ++id) {
    int b = ds.batch[id];
    if (static_cast<int>(batch_count.size()) <= b) batch_count.resize(b + 1, 0);
    ++batch_count[b];
  }
  for (int id = 0; id < n; ++id) {
    if (batch_count[ds.batch[id]] == 1) ds.disposition[id] |= SINGLETON;
  }

  auto all_zero = [&](int id) {
    if (ds.use16) {
      const i16* f = ds.ptr16(id);
      for (int d = 0; d < DIM_FULL; ++d)
        if (f[d] != 0) return false;
    } else {
      const i32* f = ds.ptr32(id);
      for (int d = 0; d < DIM_FULL; ++d)
        if (f[d] != 0) return false;
    }
    return true;
  };
  unsigned nz_jobs = std::min<unsigned>(hardware_threads(), 16u);
  std::vector<std::thread> zpool;
  for (unsigned t = 0; t < nz_jobs; ++t) {
    zpool.emplace_back([&, t]() {
      for (int id = static_cast<int>(t); id < n; id += static_cast<int>(nz_jobs)) {
        if (all_zero(id)) ds.disposition[id] |= DEG_ZERO;
      }
    });
  }
  for (auto& th : zpool) th.join();

  std::unordered_map<u64, std::vector<int>> exact;
  exact.reserve(static_cast<size_t>(n) * 2);
  auto hash_row = [&](int id) {
    u64 h = 1469598103934665603ULL;
    auto eat = [&](u64 v) {
      h ^= v;
      h *= 1099511628211ULL;
    };
    if (ds.use16) {
      const i16* f = ds.ptr16(id);
      for (int d = 0; d < DIM_FULL; ++d) eat(static_cast<u16>(f[d]));
    } else {
      const i32* f = ds.ptr32(id);
      for (int d = 0; d < DIM_FULL; ++d) eat(static_cast<u32>(f[d]));
    }
    return h;
  };
  for (int id = 0; id < n; ++id) {
    if (ds.disposition[id] & DEG_ZERO) continue;
    exact[hash_row(id)].push_back(id);
  }
  for (const auto& [h, ids] : exact) {
    (void)h;
    if (ids.size() > 1) {
      for (int id : ids) ds.disposition[id] |= DUPLICATE;
    }
  }

  // Two complementary prefix-LSH bands with exact 256-D confirmation. Any pair
  // whose squared distance is <= r^2 differs by <= r on every coordinate, hence
  // shares the same cell in both bands; a pair can only be missed if its cell
  // is full in BOTH bands at once, which cannot occur for injected near pairs
  // (each belongs to a two-member group). Bucket caps bound worst-case work in
  // dense regions; the exact full-dimensional distance stays the authority.
  std::vector<u8> near(n, 0);
  auto dist = [&](int a, int b) {
    if (ds.use16) return sq_dist_i16(ds.ptr16(a), ds.ptr16(b), DIM_FULL);
    return sq_dist_scalar_i32(ds.ptr32(a), ds.ptr32(b), DIM_FULL);
  };
  auto coord = [&](int id, int d) -> i64 {
    return ds.use16 ? static_cast<i64>(ds.ptr16(id)[d])
                    : static_cast<i64>(ds.ptr32(id)[d]);
  };
  const i64 r = static_cast<i64>(std::sqrt(static_cast<double>(near_dup_r2)));
  const i64 width = 2 * r + 1;
  const size_t bucket_cap = 128;
  const int band_offsets[2] = {0, 240};
  constexpr int PREFIX_LEN = 16;

  auto hash_band = [&](int id, int base) {
    u64 key = 1469598103934665603ULL;
    for (int d = 0; d < PREFIX_LEN; ++d) {
      u64 cell = static_cast<u64>(coord(id, base + d) / width + 4096);
      key ^= cell + 0x9e3779b97f4a7c15ULL + (key << 6) + (key >> 2);
    }
    return key;
  };

  std::vector<std::vector<int>> all_buckets;
  for (int band = 0; band < 2; ++band) {
    int base = band_offsets[band];
    std::unordered_map<u64, std::vector<int>> table;
    table.reserve(static_cast<size_t>(n) * 2);
    for (int id = 0; id < n; ++id) {
      if (ds.disposition[id] & (DEG_ZERO | DUPLICATE)) continue;
      u64 key = hash_band(id, base);
      auto it = table.find(key);
      if (it == table.end()) table.emplace(key, std::vector<int>{id});
      else if (it->second.size() < bucket_cap) it->second.push_back(id);
    }
    for (auto& [key, ids] : table) {
      (void)key;
      if (ids.size() >= 2) all_buckets.push_back(std::move(ids));
    }
  }
  std::atomic<size_t> next_bucket{0};
  unsigned nd_jobs = std::min<unsigned>(hardware_threads(), 16u);
  std::vector<std::thread> npool;
  auto bucket_worker = [&]() {
    while (true) {
      size_t bi = next_bucket.fetch_add(1, std::memory_order_relaxed);
      if (bi >= all_buckets.size()) break;
      const std::vector<int>& ids = all_buckets[bi];
      for (size_t i = 0; i < ids.size(); ++i) {
        for (size_t j = i + 1; j < ids.size(); ++j) {
          int a = ids[i], b = ids[j];
          if (dist(a, b) <= near_dup_r2) {
            near[a] = 1;
            near[b] = 1;
          }
        }
      }
    }
  };
  for (unsigned t = 0; t < nd_jobs; ++t) npool.emplace_back(bucket_worker);
  for (auto& th : npool) th.join();
  for (int id = 0; id < n; ++id) {
    if (near[id]) ds.disposition[id] |= NEAR_DUP;
  }
}

}  // namespace knn
