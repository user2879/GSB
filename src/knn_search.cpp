#include "common.h"
#include "dataset.h"
#include "search_util.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>

using namespace knn;

namespace {

struct EngineConfig {
  std::string data_dir;
  std::string out_dir;
  int threads = static_cast<int>(hardware_threads());
  std::string ingest = "identity";
};

std::vector<int> build_order(const Dataset& ds, const std::string& mode, u64 seed) {
  std::vector<int> order(ds.n);
  for (int i = 0; i < ds.n; ++i) order[i] = i;
  if (mode == "identity") return order;
  Rng rng(seed);
  for (int i = ds.n - 1; i > 0; --i) {
    int j = static_cast<int>(rng.next_u32() % static_cast<u32>(i + 1));
    std::swap(order[i], order[j]);
  }
  return order;
}

}  // namespace

int main(int argc, char** argv) {
  EngineConfig cfg;
  u64 ingest_seed = 987654321ULL;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&](const char* name) -> std::string {
      if (i + 1 >= argc) throw std::runtime_error(std::string("missing value for ") + name);
      return argv[++i];
    };
    if (a == "--data") cfg.data_dir = next("--data");
    else if (a == "--out") cfg.out_dir = next("--out");
    else if (a == "--threads") cfg.threads = std::max(1, std::stoi(next("--threads")));
    else if (a == "--ingestion") cfg.ingest = next("--ingestion");
    else if (a == "--ingest-seed") ingest_seed = std::stoull(next("--ingest-seed"));
    else throw std::runtime_error("unknown argument: " + a);
  }
  if (cfg.data_dir.empty() || cfg.out_dir.empty()) {
    throw std::runtime_error("usage: knn_search --data DIR --out DIR [--threads N] "
                             "[--ingestion identity|shuffled]");
  }

  Timer wall;
  Timer stage;
  Dataset ds = load_features(join_path(cfg.data_dir, "features.bin"));
  Projection proj = load_projection(join_path(cfg.data_dir, "projection.bin"));
  int q = 0;
  bool q16cap = true;
  std::vector<i32> qflat = load_query_features(join_path(cfg.data_dir, "queries.bin"), q, q16cap);
  std::vector<i64> thresholds =
      load_thresholds(join_path(cfg.data_dir, "thresholds.bin"), q);
  double t_load = stage.elapsed_sec();
  stage.reset();
  classify_dispositions(ds);
  double t_classify = stage.elapsed_sec();
  stage.reset();
  compute_projections(ds, proj);
  double t_project = stage.elapsed_sec();
  stage.reset();
  std::vector<int> order = build_order(ds, cfg.ingest, ingest_seed);

  std::vector<std::vector<Neighbor>> results(q);
  std::atomic<int> next_query{0};
  const int nthreads = std::min(cfg.threads, q);

  auto worker = [&]() {
    std::vector<i16> q16row(DIM_FULL);
    while (true) {
      int qi = next_query.fetch_add(1, std::memory_order_relaxed);
      if (qi >= q) break;
      const i32* q32 = qflat.data() + static_cast<size_t>(qi) * DIM_FULL;
      for (int d = 0; d < DIM_FULL; ++d) q16row[d] = static_cast<i16>(q32[d]);
      std::vector<i32> qp = project_query(q32, proj);
      // Phase 1: exact full-dimensional scan. Only full distances enter the
      // deterministic Top-K, so the hot loop is a tight AVX2 kernel with no
      // projection work and no per-candidate heap churn beyond K=20 compares.
      TopK top(TOP_K);
      for (int pos = 0; pos < ds.n; ++pos) {
        int id = order[pos];
        if (ds.excluded(id)) continue;
        i64 df = full_distance(ds, id, q16row.data(), q32);
        Neighbor cand{df, 0, id};
        if (top.better(cand)) top.insert(cand);
      }
      // Phase 2: projected comparable distances are needed only for the 20
      // winners (ledger + ordering diagnostics + anomaly threshold).
      std::vector<Neighbor> nb = top.sorted();
      for (Neighbor& x : nb) x.dist_proj = projected_distance(ds, x.id, qp.data());
      results[qi] = std::move(nb);
    }
  };

  std::vector<std::thread> pool;
  pool.reserve(nthreads);
  for (int t = 0; t < nthreads; ++t) pool.emplace_back(worker);
  for (auto& th : pool) th.join();
  double t_scan = stage.elapsed_sec();
  stage.reset();

  save_result_binary(join_path(cfg.out_dir, "result_knn.bin"), q, results);

  std::ofstream ledger;
  open_out(ledger, join_path(cfg.out_dir, "inspection_ledger.csv"));
  ledger << "query_id,anomaly,threshold_proj,max_proj_dist,max_full_dist,relation,"
            "neighbor_rank,sample_id,batch_id,full_dist_sq,proj_dist_sq,duplicate_or_near_dup\n";
  int anomalies = 0;
  i64 total_concord = 0;
  i64 total_pairs = 0;
  int extreme_inversions = 0;
  for (int qi = 0; qi < q; ++qi) {
    const auto& nb = results[qi];
    i64 max_proj = nb.back().dist_proj;
    i64 max_full = nb.back().dist_full;
    i64 threshold = thresholds[qi];
    bool anomaly = max_proj > threshold;
    if (anomaly) ++anomalies;
    std::string relation = anomaly ? "max_proj_dist > threshold" : "max_proj_dist <= threshold";
    for (int r = 0; r < TOP_K; ++r) {
      const Neighbor& x = nb[r];
      u8 flags = ds.disposition[x.id];
      bool dupish = (flags & (DUPLICATE | NEAR_DUP)) != 0;
      ledger << qi << ',' << (anomaly ? 1 : 0) << ',' << threshold << ',' << max_proj << ','
             << max_full << ',' << relation << ',' << (r + 1) << ',' << x.id << ','
             << ds.batch[x.id] << ',' << x.dist_full << ',' << x.dist_proj << ','
             << (dupish ? 1 : 0) << '\n';
    }
    double c = ordering_concordance(nb);
    i64 comparable = 0;
    for (size_t i = 0; i < nb.size(); ++i)
      for (size_t j = i + 1; j < nb.size(); ++j)
        if (nb[i].dist_full != nb[j].dist_full) ++comparable;
    total_pairs += comparable;
    total_concord += static_cast<i64>(c * comparable + 0.5);
    if (nb.front().dist_full < nb.back().dist_full &&
        nb.front().dist_proj >= nb.back().dist_proj) {
      ++extreme_inversions;
    }
  }
  ledger.close();
  save_disposition_csv(ds, join_path(cfg.out_dir, "disposition_report.csv"));

  double seconds = wall.elapsed_sec();
  long peak = peak_rss_bytes();
  double mib = peak / (1024.0 * 1024.0);
  double concord = total_pairs ? static_cast<double>(total_concord) / total_pairs : 1.0;
  double t_output = stage.elapsed_sec();
  std::ofstream metrics;
  open_out(metrics, join_path(cfg.out_dir, "metrics.json"));
  metrics << "{\n"
          << "  \"samples\": " << ds.n << ",\n"
          << "  \"queries\": " << q << ",\n"
          << "  \"threads\": " << nthreads << ",\n"
          << "  \"anomaly_queries\": " << anomalies << ",\n"
          << "  \"nearest_farthest_inversions\": " << extreme_inversions << ",\n"
          << "  \"ordering_concordance\": " << concord << ",\n"
          << "  \"elapsed_seconds\": " << seconds << ",\n"
          << "  \"peak_rss_bytes\": " << peak << ",\n"
          << "  \"peak_rss_mib\": " << mib << ",\n"
          << "  \"stage_load_seconds\": " << t_load << ",\n"
          << "  \"stage_classify_seconds\": " << t_classify << ",\n"
          << "  \"stage_project_seconds\": " << t_project << ",\n"
          << "  \"stage_scan_seconds\": " << t_scan << ",\n"
          << "  \"stage_output_seconds\": " << t_output << ",\n"
          << "  \"ingestion\": \"" << cfg.ingest << "\"\n"
          << "}\n";
  metrics.close();

  std::printf("searched q=%d n=%d anomalies=%d concordance=%.4f inversions=%d "
              "time=%.3fs peak_rss=%.1fMiB\n",
              q, ds.n, anomalies, concord, extreme_inversions, seconds, mib);
  return 0;
}
