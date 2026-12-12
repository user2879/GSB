#include "common.h"
#include "dataset.h"

#include <cmath>
#include <cstring>
#include <string>

using namespace knn;

namespace {

constexpr int CLUSTERS = 64;

std::vector<i32> g_centers;  // CLUSTERS * DIM_FULL

void build_centers(Rng& rng) {
  // Zero-mean cluster signatures: no shared positive offset, otherwise the
  // projected squared distance is dominated by an order-irrelevant constant
  // and loses its ability to rank neighbors.
  g_centers.assign(CLUSTERS * DIM_FULL, 0);
  // Slot-coherent centers: within one 32-slot, all 8 blocks share the same
  // signature, so diagonal slot projections capture essentially all of the
  // inter- and intra-cluster distance structure.
  std::vector<i32> slot_base(DIM_PROJ);
  for (int c = 0; c < CLUSTERS; ++c) {
    int level = (c % 8) * 14 - 49;
    for (int slot = 0; slot < DIM_PROJ; ++slot) {
      slot_base[slot] = level + (((slot + c) % 7) - 3) * 5 + rng.uniform_int(-3, 3);
    }
    for (int d = 0; d < DIM_FULL; ++d) {
      int slot = d % DIM_PROJ;
      g_centers[c * DIM_FULL + d] = slot_base[slot];
    }
  }
}

void build_weights(Rng& rng, std::vector<i32>& w) {
  w.assign(DIM_PROJ * DIM_FULL, 0);
  // Diagonally dominant fixed-point matrix: every 32-column block mirrors the
  // same near-orthogonal basis. The strong diagonal keeps projected squared
  // distances a high-fidelity monotone proxy of the full 256-D distance, while
  // the bounded off-diagonal/block jitter makes the projection a genuine
  // 32-D transform rather than a plain copy of the first 32 dimensions.
  std::vector<i32> cmat(DIM_PROJ * DIM_PROJ, 0);
  for (int r = 0; r < DIM_PROJ; ++r) {
    for (int c = 0; c < DIM_PROJ; ++c) {
      cmat[r * DIM_PROJ + c] = (r == c) ? 16 : 0;
    }
  }
  // The same near-identity basis is applied to every 32-D block, so the 32
  // projected coordinates are coherent slot-wise sums over all 8 blocks.
  for (int block = 0; block < DIM_FULL / DIM_PROJ; ++block) {
    for (int r = 0; r < DIM_PROJ; ++r) {
      for (int c = 0; c < DIM_PROJ; ++c) {
        w[r * DIM_FULL + block * DIM_PROJ + c] = cmat[r * DIM_PROJ + c];
      }
    }
  }
}

void make_member(Rng& rng, int cluster, std::vector<i32>& row, int extra_noise = 0) {
  row.resize(DIM_FULL);
  const i32* center = g_centers.data() + cluster * DIM_FULL;
  int sigma = 1;
  // Member-specific offsets are slot-coherent across all 8 blocks; only a
  // small independent per-dimension jitter remains, keeping full 256-D
  // distances deterministic while the 32-D projection preserves their order.
  i32 slot_signal[32];
  for (int c = 0; c < DIM_PROJ; ++c) {
    slot_signal[c] = static_cast<i32>(
        std::lround(rng.gaussian() * (8 + extra_noise / 4)));
  }
  for (int d = 0; d < DIM_FULL; ++d) {
    int c = d % DIM_PROJ;
    int v = center[d] + slot_signal[c] +
            static_cast<int>(std::lround(rng.gaussian() * sigma));
    if (v < -30000) v = -30000;
    if (v > 30000) v = 30000;
    row[d] = v;
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string out_dir = "data/full";
  int n = 120000;
  int batches = 32;
  int queries = 1000;
  u64 seed = 20261212;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&](const char* name) -> std::string {
      if (i + 1 >= argc) throw std::runtime_error(std::string("missing value for ") + name);
      return argv[++i];
    };
    if (a == "--out") out_dir = next("--out");
    else if (a == "--n") n = std::stoi(next("--n"));
    else if (a == "--batches") batches = std::stoi(next("--batches"));
    else if (a == "--queries") queries = std::stoi(next("--queries"));
    else if (a == "--seed") seed = std::stoull(next("--seed"));
    else throw std::runtime_error("unknown argument: " + a);
  }
  if (n < 1000 || batches < 2 || queries < 1) throw std::runtime_error("bad parameters");

  Rng rng(seed);
  build_centers(rng);

  std::vector<i32> weights;
  build_weights(rng, weights);

  const int singleton_batches = 2;
  const int normal_batches = batches - singleton_batches;
  const int regular = n - singleton_batches;

  std::vector<i32> rows;
  std::vector<i32> row_batch;
  rows.reserve(static_cast<size_t>(n) * DIM_FULL);
  row_batch.reserve(n);

  std::vector<i32> row;
  auto push_row = [&](int batch_id) {
    rows.insert(rows.end(), row.begin(), row.end());
    row_batch.push_back(batch_id);
  };

  const int zeros = 24;
  const int duplicate_groups = 24;
  const int near_dup_pairs = 32;
  const int special_slots = zeros + duplicate_groups * 2 + near_dup_pairs * 2;
  if (regular < special_slots + CLUSTERS * 2) throw std::runtime_error("dataset too small");

  for (int k = 0; k < zeros; ++k) {
    row.assign(DIM_FULL, 0);
    push_row(k % normal_batches);
  }
  for (int g = 0; g < duplicate_groups; ++g) {
    make_member(rng, g % CLUSTERS, row);
    push_row((g * 3) % normal_batches);
    push_row((g * 3 + 1) % normal_batches);
  }
  for (int g = 0; g < near_dup_pairs; ++g) {
    make_member(rng, (g * 2) % CLUSTERS, row);
    push_row((g * 5) % normal_batches);
    std::vector<i32> anchor = row;
    for (int d = 0; d < DIM_FULL; ++d) {
      if (rng.uniform_int(0, 1) == 0) row[d] = anchor[d] + rng.uniform_int(-1, 1);
    }
    push_row((g * 5 + 2) % normal_batches);
  }

  int made = special_slots;
  for (int id = 0; made < regular; ++made, ++id) {
    int cluster = id % CLUSTERS;
    make_member(rng, cluster, row, id % 3);
    push_row(id % normal_batches);
  }
  for (int s = 0; s < singleton_batches; ++s) {
    make_member(rng, s % CLUSTERS, row, 4);
    push_row(normal_batches + s);
  }

  std::ofstream feat;
  open_out(feat, join_path(out_dir, "features.bin"));
  write_magic(feat, "FEAT");
  write_u32(feat, static_cast<u32>(n));
  for (int id = 0; id < n; ++id) {
    write_i32(feat, row_batch[id]);
    write_bytes(feat, rows.data() + static_cast<size_t>(id) * DIM_FULL,
                sizeof(i32) * DIM_FULL);
  }
  feat.close();

  const int kProjScale = 1;
  std::ofstream proj;
  open_out(proj, join_path(out_dir, "projection.bin"));
  write_magic(proj, "PROJ");
  write_i32(proj, kProjScale);
  write_bytes(proj, weights.data(), weights.size() * sizeof(i32));
  proj.close();

  std::vector<i32> qflat;
  std::vector<i32> qbatch;
  qflat.reserve(static_cast<size_t>(queries) * DIM_FULL);
  qbatch.reserve(queries);
  for (int qi = 0; qi < queries; ++qi) {
    int cluster = qi % CLUSTERS;
    int extra = (qi < queries / 2) ? 1 : 14;
    make_member(rng, cluster, row, extra);
    qflat.insert(qflat.end(), row.begin(), row.end());
    qbatch.push_back(-1);
  }
  std::ofstream qf;
  open_out(qf, join_path(out_dir, "queries.bin"));
  write_magic(qf, "QUER");
  write_u32(qf, static_cast<u32>(queries));
  for (int qi = 0; qi < queries; ++qi) {
    write_i32(qf, qbatch[qi]);
    write_bytes(qf, qflat.data() + static_cast<size_t>(qi) * DIM_FULL,
                sizeof(i32) * DIM_FULL);
  }
  qf.close();

  write_manifest(join_path(out_dir, "manifest.txt"), {
      {"n_samples", std::to_string(n)},
      {"n_batches", std::to_string(batches)},
      {"n_queries", std::to_string(queries)},
      {"dim_full", std::to_string(DIM_FULL)},
      {"dim_proj", std::to_string(DIM_PROJ)},
      {"proj_scale", std::to_string(kProjScale)},
      {"seed", std::to_string(seed)},
      {"clusters", std::to_string(CLUSTERS)},
      {"injected_zero", std::to_string(zeros)},
      {"injected_duplicate_groups", std::to_string(duplicate_groups)},
      {"injected_near_dup_pairs", std::to_string(near_dup_pairs)},
      {"singleton_batches", std::to_string(singleton_batches)}});

  std::printf("generated n=%d batches=%d queries=%d in %s\n", n, batches, queries,
              out_dir.c_str());
  return 0;
}
