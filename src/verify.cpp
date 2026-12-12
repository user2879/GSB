#include "common.h"
#include "dataset.h"
#include "search_util.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>

using namespace knn;

namespace {

struct CheckResult {
  std::string name;
  bool pass;
  std::string detail;
};

std::vector<std::vector<std::string>> read_csv(const std::string& path) {
  std::ifstream is;
  is.open(path);
  if (!is) throw std::runtime_error("cannot open " + path);
  std::vector<std::vector<std::string>> rows;
  std::string line;
  bool header = true;
  while (std::getline(is, line)) {
    if (header) { header = false; continue; }
    if (line.empty()) continue;
    std::stringstream ss(line);
    std::vector<std::string> cells;
    std::string cell;
    while (std::getline(ss, cell, ',')) cells.push_back(cell);
    rows.push_back(cells);
  }
  return rows;
}

double global_concordance(const std::vector<std::vector<Neighbor>>& all,
                          int& extreme_inversions) {
  i64 concord = 0, comparable = 0;
  extreme_inversions = 0;
  for (const auto& nb : all) {
    for (size_t i = 0; i < nb.size(); ++i) {
      for (size_t j = i + 1; j < nb.size(); ++j) {
        if (nb[i].dist_full == nb[j].dist_full) continue;
        ++comparable;
        if ((nb[i].dist_full - nb[j].dist_full) *
                (nb[i].dist_proj - nb[j].dist_proj) > 0)
          ++concord;
      }
    }
    if (nb.front().dist_full < nb.back().dist_full &&
        nb.front().dist_proj >= nb.back().dist_proj) {
      ++extreme_inversions;
    }
  }
  return comparable ? static_cast<double>(concord) / comparable : 1.0;
}

bool perf_combo(double sec, double mib) {
  return (sec <= 60.0 && mib <= 384.0) || (sec <= 110.0 && mib <= 224.0) ||
         (sec <= 170.0 && mib <= 160.0);
}

bool perf_rule7(double sec, double mib) {
  return (mib <= 192.0 && sec <= 150.0) || (sec <= 75.0 && mib <= 448.0);
}

int run_scale_checks(const std::string& dir, const std::string& run_dir,
                     std::vector<CheckResult>& results) {
  Dataset ds = load_features(join_path(dir, "features.bin"));
  classify_dispositions(ds);
  int q = 0;
  auto truth = load_result_binary(join_path(dir, "truth_knn.bin"), q);
  auto got = load_result_binary(join_path(run_dir, "result_knn.bin"), q);

  int id_mismatch = 0;
  int dist_mismatch = 0;
  for (int qi = 0; qi < q; ++qi) {
    for (int r = 0; r < TOP_K; ++r) {
      if (got[qi][r].id != truth[qi][r].id) ++id_mismatch;
      if (got[qi][r].dist_full != truth[qi][r].dist_full) ++dist_mismatch;
      if (got[qi][r].dist_proj != truth[qi][r].dist_proj) ++dist_mismatch;
    }
  }
  results.push_back({"neighbor_id_zero_diff[" + dir + "]", id_mismatch == 0,
                     "mismatched neighbor rows=" + std::to_string(id_mismatch)});
  results.push_back({"distance_zero_diff[" + dir + "]", dist_mismatch == 0,
                     "mismatched distance cells=" + std::to_string(dist_mismatch)});

  int zero_in_top = 0;
  std::set<int> seen;
  for (int qi = 0; qi < q; ++qi) {
    seen.clear();
    for (const auto& x : got[qi]) {
      seen.insert(x.id);
      if (ds.excluded(x.id)) ++zero_in_top;
    }
    if (static_cast<int>(seen.size()) != TOP_K) ++zero_in_top;
  }
  results.push_back({"no_degenerate_or_duplicate_collision_in_top20[" + dir + "]",
                     zero_in_top == 0,
                     "violations=" + std::to_string(zero_in_top)});

  int inversions = 0;
  double concord = global_concordance(got, inversions);
  results.push_back({"ordering_concordance_ge_0.98[" + dir + "]", concord >= 0.98,
                     "concordance=" + std::to_string(concord)});
  results.push_back({"nearest_farthest_inversions_zero[" + dir + "]",
                     inversions == 0, "inversions=" + std::to_string(inversions)});

  auto disp_rows = read_csv(join_path(run_dir, "disposition_report.csv"));
  int missing = 0;
  int zeros = 0, dups = 0, singles = 0, excluded_in_ledger = 0;
  std::vector<int> batch_count;
  for (int id = 0; id < ds.n; ++id) {
    int b = ds.batch[id];
    if (static_cast<int>(batch_count.size()) <= b) batch_count.resize(b + 1, 0);
    ++batch_count[b];
  }
  std::set<int> covered;
  for (const auto& row : disp_rows) {
    int id = std::stoi(row[0]);
    covered.insert(id);
    const std::string& text = row[2];
    if (text.find("zero_excluded") != std::string::npos) ++zeros;
    if (text.find("duplicate_retained") != std::string::npos) ++dups;
    if (text.find("singleton_batch_retained") != std::string::npos) ++singles;
  }
  if (static_cast<int>(covered.size()) != ds.n) missing = ds.n - covered.size();
  int expect_zeros = 0, expect_dups = 0, expect_singles = 0, expect_nears = 0;
  for (int id = 0; id < ds.n; ++id) {
    if (ds.disposition[id] & DEG_ZERO) ++expect_zeros;
    if (ds.disposition[id] & DUPLICATE) ++expect_dups;
    if (ds.disposition[id] & SINGLETON) ++expect_singles;
    if (ds.disposition[id] & NEAR_DUP) ++expect_nears;
  }
  int min_zeros = 0, min_dup_groups = 0, min_near_pairs = 0, min_singletons = 0;
  std::string manifest_path = join_path(dir, "manifest.txt");
  std::ifstream mis(manifest_path);
  if (mis) {
    std::string mline;
    while (std::getline(mis, mline)) {
      auto eat = [&](const std::string& key) -> int {
        if (mline.rfind(key + "=", 0) == 0) return std::stoi(mline.substr(key.size() + 1));
        return -1;
      };
      int v;
      if ((v = eat("injected_zero")) >= 0) min_zeros = v;
      if ((v = eat("injected_duplicate_groups")) >= 0) min_dup_groups = v;
      if ((v = eat("injected_near_dup_pairs")) >= 0) min_near_pairs = v;
      if ((v = eat("singleton_batches")) >= 0) min_singletons = v;
    }
  }
  int near_rows = 0;
  for (const auto& row : disp_rows) {
    if (row[2].find("near_duplicate_retained") != std::string::npos) ++near_rows;
  }
  bool disposition_ok = missing == 0 && zeros >= min_zeros && zeros == expect_zeros &&
                        dups >= 2 * min_dup_groups &&
                        singles >= min_singletons && singles > 0 &&
                        near_rows >= 2 * min_near_pairs &&
                        expect_zeros > 0 && expect_dups > 0 && expect_singles > 0 &&
                        near_rows > 0;
  results.push_back({"explicit_disposition_for_every_sample[" + dir + "]", disposition_ok,
                     "missing=" + std::to_string(missing) + " zeros=" + std::to_string(zeros) +
                         " duplicates=" + std::to_string(dups) +
                         " near_dups=" + std::to_string(near_rows) +
                         " singletons=" + std::to_string(singles)});

  auto ledger = read_csv(join_path(run_dir, "inspection_ledger.csv"));
  std::map<int, int> rows_per_query;
  int bad_relation = 0;
  int untraceable = 0;
  for (const auto& row : ledger) {
    int qi = std::stoi(row[0]);
    ++rows_per_query[qi];
    i64 threshold = std::stoll(row[2]);
    i64 max_proj = std::stoll(row[3]);
    const std::string& relation = row[5];
    int sample_id = std::stoi(row[7]);
    if (sample_id < 0 || sample_id >= ds.n) ++untraceable;
    bool expect_anomaly = max_proj > threshold;
    bool marked = row[1] == "1";
    if (expect_anomaly != marked) ++bad_relation;
    if ((expect_anomaly && relation != "max_proj_dist > threshold") ||
        (!expect_anomaly && relation != "max_proj_dist <= threshold")) {
      ++bad_relation;
    }
  }
  bool ledger_ok = static_cast<int>(rows_per_query.size()) == q && untraceable == 0 &&
                   bad_relation == 0;
  for (const auto& [qi, cnt] : rows_per_query) {
    (void)qi;
    if (cnt != TOP_K) ledger_ok = false;
  }
  results.push_back({"ledger_threshold_boundary_and_traceability[" + dir + "]", ledger_ok,
                     "bad_relation=" + std::to_string(bad_relation) +
                         " untraceable=" + std::to_string(untraceable)});
  (void)excluded_in_ledger;
  return q;
}

void add_perf_checks(const std::string& run_dir, int target_n, int target_q,
                     std::vector<CheckResult>& results) {
  std::ifstream is(join_path(run_dir, "metrics.json"));
  std::stringstream ss;
  ss << is.rdbuf();
  std::string content = ss.str();
  auto extract = [&](const std::string& key) -> double {
    auto pos = content.find(key);
    if (pos == std::string::npos) return -1.0;
    pos = content.find(':', pos);
    return std::stod(content.substr(pos + 1));
  };
  double sec = extract("elapsed_seconds");
  double mib = extract("peak_rss_mib");
  int samples = static_cast<int>(extract("\"samples\""));
  int queries = static_cast<int>(extract("\"queries\""));
  (void)samples;
  (void)queries;

  if (target_n == 80000 && target_q == 600) {
    results.push_back({"perf_combo_80k_600q", perf_combo(sec, mib),
                       "time=" + std::to_string(sec) + "s rss=" + std::to_string(mib) + "MiB"});
  }
  if (target_n == 120000 && target_q == 1000) {
    bool rule6 = sec <= 240.0 && mib <= 512.0 &&
                 !(sec > 60.0 && mib > 384.0) && !(sec > 110.0 && mib > 224.0) &&
                 !(sec > 170.0 && mib > 160.0);
    results.push_back({"perf_120k_1000q", rule6,
                       "time=" + std::to_string(sec) + "s rss=" + std::to_string(mib) + "MiB"});
  }
  results.push_back({"perf_rule7_same_run", perf_rule7(sec, mib),
                     "time=" + std::to_string(sec) + "s rss=" + std::to_string(mib) + "MiB"});
}

}  // namespace

int main(int argc, char** argv) {
  std::string mode;
  std::string dir, run_a, run_b, run_c;
  int target_n = 0, target_q = 0;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> std::string { return argv[++i]; };
    if (a == "--mode") mode = next();
    else if (a == "--data") dir = next();
    else if (a == "--run-a") run_a = next();
    else if (a == "--run-b") run_b = next();
    else if (a == "--run-c") run_c = next();
    else if (a == "--target-n") target_n = std::stoi(next());
    else if (a == "--target-q") target_q = std::stoi(next());
    else throw std::runtime_error("unknown argument: " + a);
  }

  std::vector<CheckResult> results;
  if (mode == "scale") {
    run_scale_checks(dir, run_a, results);
    if (target_n) add_perf_checks(run_a, target_n, target_q, results);
  } else if (mode == "ingestion") {
    int q = 0;
    auto a = load_result_binary(join_path(run_a, "result_knn.bin"), q);
    int q2 = 0;
    auto b = load_result_binary(join_path(run_b, "result_knn.bin"), q2);
    int diffs = 0;
    if (q != q2) diffs = q * TOP_K;
    for (int qi = 0; qi < std::min(q, q2); ++qi) {
      for (int r = 0; r < TOP_K; ++r) {
        if (a[qi][r].id != b[qi][r].id || a[qi][r].dist_full != b[qi][r].dist_full ||
            a[qi][r].dist_proj != b[qi][r].dist_proj) {
          ++diffs;
        }
      }
    }
    results.push_back({"ingestion_order_independent", diffs == 0,
                       "differing neighbor cells=" + std::to_string(diffs)});
    auto la = read_csv(join_path(run_a, "inspection_ledger.csv"));
    auto lb = read_csv(join_path(run_b, "inspection_ledger.csv"));
    int flag_diff = 0;
    if (la.size() != lb.size()) flag_diff = 1;
    size_t rows = std::min(la.size(), lb.size());
    for (size_t i = 0; i < rows; ++i) {
      if (la[i][0] != lb[i][0] || la[i][1] != lb[i][1] || la[i][2] != lb[i][2]) ++flag_diff;
    }
    results.push_back({"anomaly_flag_ingestion_independent", flag_diff == 0,
                       "flag differences=" + std::to_string(flag_diff)});
  } else if (mode == "cross-scale") {
    int qa = 0, qb = 0;
    auto a = load_result_binary(join_path(run_a, "result_knn.bin"), qa);
    auto b = load_result_binary(join_path(run_b, "result_knn.bin"), qb);
    int q = std::min(qa, qb);
    int flag_diff = 0;
    auto la = read_csv(join_path(run_a, "inspection_ledger.csv"));
    auto lb = read_csv(join_path(run_b, "inspection_ledger.csv"));
    std::map<std::pair<int, int>, std::string> ma, mb;
    for (const auto& row : la) ma[{std::stoi(row[0]), std::stoi(row[6])}] = row[1];
    for (const auto& row : lb) mb[{std::stoi(row[0]), std::stoi(row[6])}] = row[1];
    for (int qi = 0; qi < q; ++qi) {
      if (ma[{qi, 1}] != mb[{qi, 1}]) ++flag_diff;
    }
    results.push_back({"anomaly_flag_stable_across_40k_120k", flag_diff == 0,
                       "flag differences on shared queries=" + std::to_string(flag_diff)});
  } else {
    throw std::runtime_error("unknown --mode: scale|ingestion|cross-scale");
  }

  bool all_pass = true;
  for (const auto& r : results) {
    std::printf("[%s] %s :: %s\n", r.pass ? "PASS" : "FAIL", r.name.c_str(), r.detail.c_str());
    all_pass = all_pass && r.pass;
  }
  std::printf(all_pass ? "VERIFY RESULT: ALL PASS\n" : "VERIFY RESULT: FAILURES PRESENT\n");
  return all_pass ? 0 : 2;
}
