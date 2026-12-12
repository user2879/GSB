#include "common.h"
#include "dataset.h"
#include "search_util.h"
#include "distance.h"

#include <cstdio>
#include <string>

using namespace knn;

int main(int argc, char** argv) {
  std::string dir;
  std::string inherit_dir;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--data" && i + 1 < argc) dir = argv[++i];
    else if (a == "--inherit-thresholds" && i + 1 < argc) inherit_dir = argv[++i];
    else throw std::runtime_error("unknown argument: " + a);
  }
  if (dir.empty()) throw std::runtime_error("usage: build_truth --data DIR [--inherit-thresholds DIR]");

  Dataset ds = load_features(join_path(dir, "features.bin"));
  Projection proj = load_projection(join_path(dir, "projection.bin"));
  int q = 0;
  bool q16 = true;
  std::vector<i32> qflat = load_query_features(join_path(dir, "queries.bin"), q, q16);
  (void)q16;

  classify_dispositions(ds);
  compute_projections(ds, proj);

  std::vector<i64> thresholds;
  if (!inherit_dir.empty()) {
    thresholds = load_thresholds(join_path(inherit_dir, "thresholds.bin"), q);
  } else {
    thresholds.assign(q, 0);
  }

  std::vector<std::vector<Neighbor>> all(q);
  std::vector<i16> q16row(DIM_FULL);

  for (int qi = 0; qi < q; ++qi) {
    const i32* q32 = qflat.data() + static_cast<size_t>(qi) * DIM_FULL;
    for (int d = 0; d < DIM_FULL; ++d) q16row[d] = static_cast<i16>(q32[d]);
    std::vector<i32> qp = project_query(q32, proj);

    TopK top(TOP_K);
    for (int id = 0; id < ds.n; ++id) {
      if (ds.excluded(id)) continue;  // all-zero degenerate samples never take a slot
      i64 df = ds.use16 ? sq_dist_scalar_i16(ds.ptr16(id), q16row.data(), DIM_FULL)
                        : sq_dist_scalar_i32(ds.ptr32(id), q32, DIM_FULL);
      Neighbor cand{df, 0, id};
      if (top.better(cand)) top.insert(cand);
    }
    all[qi] = top.sorted();
    for (Neighbor& x : all[qi]) x.dist_proj = projected_distance(ds, x.id, qp.data());
    if (inherit_dir.empty()) {
      i64 margin = 4000 + qi % 7 * 257;
      i64 d20 = all[qi].back().dist_proj;
      thresholds[qi] = (qi % 5 == 0) ? d20 + margin : d20 - margin;
    }
  }

  save_result_binary(join_path(dir, "truth_knn.bin"), q, all);
  std::ofstream tf;
  open_out(tf, join_path(dir, "thresholds.bin"));
  write_magic(tf, "THRS");
  write_u32(tf, static_cast<u32>(q));
  for (i64 t : thresholds) write_i64(tf, t);
  tf.close();
  save_disposition_csv(ds, join_path(dir, "truth_disposition.csv"));
  std::printf("truth built for %d queries over %d samples in %s\n", q, ds.n, dir.c_str());
  return 0;
}
