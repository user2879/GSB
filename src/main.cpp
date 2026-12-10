#include "pigment/core.hpp"
#include "pigment/json.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unordered_map>
#include <vector>

using namespace pigment;
using namespace pigment::core;

namespace {

struct CliArgs {
  std::string input = "runtime/pigment-lab/input";
  std::string output = "runtime/pigment-lab/output/result.json";
  std::string reference;
  std::string manual_reviews;
  long double weight_scale = 1.0L;
  bool quiet = false;
  bool load_reference = true;
  bool load_manual_reviews = true;
};

void printHelp() {
  std::cout <<
      "pigment_eval — pigment-layer probability scoring & calibration kernel\n"
      "Usage:\n"
      "  pigment_eval [options] [input] [output]\n"
      "Options:\n"
      "  --input PATH            Batch file/directory (default: runtime/pigment-lab/input)\n"
      "  --output PATH           Result JSON path (default: runtime/pigment-lab/output/result.json)\n"
      "  --reference PATH        Independent reference JSON (default: <input>/reference.json)\n"
      "  --manual-reviews PATH   Researcher manual review JSON (default: <input>/manual_reviews.json)\n"
      "  --weight-scale S        Multiply every sample weight by S (default: 1.0)\n"
      "  --no-reference          Do not load any reference.json\n"
      "  --no-manual-review      Do not load manual_reviews.json\n"
      "  --quiet                 Suppress the stdout summary\n"
      "  -h, --help              Show this help\n";
}

std::string dirOf(const std::string& path) {
  size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? "." : path.substr(0, slash);
}

bool sameNumber(long double actual, const json::Value* ref, long double tol,
                long double& maxError) {
  if (!ref || ref->type == json::Value::Type::Null) return true;
  long double expected = ref->asNumber(0.0L);
  long double err = std::fabs(actual - expected);
  if (err > maxError) maxError = err;
  return err <= tol;
}

const json::Value* findBatchRef(const json::Value& root, const std::string& batchId) {
  const json::Value* arr = root.find("batches");
  if (!arr || arr->type != json::Value::Type::Array) {
    arr = root.find("batch_results");
  }
  if (!arr || arr->type != json::Value::Type::Array) return nullptr;
  for (const auto& item : arr->arr) {
    if (item.type != json::Value::Type::Object) continue;
    std::string id;
    if (const auto* v = item.find("batch_id")) id = v->asString();
    else if (const auto* v = item.find("id")) id = v->asString();
    if (id == batchId) return &item;
  }
  return nullptr;
}

ReferenceCheck compareReference(const std::vector<core::BatchResult>& batches,
                                 const std::string& referencePath) {
  ReferenceCheck check;
  if (referencePath.empty()) return check;
  std::string text = core::readTextFile(referencePath);
  json::Value root = json::parse(text);
  check.enabled = true;
  const long double tol = 1e-6L;

  for (const auto& batch : batches) {
    const json::Value* ref = findBatchRef(root, batch.batch_id);
    if (!ref) continue;
    ++check.checked_batches;
    bool batchOk = true;

    const json::Value* refStatus = ref->find("status");
    if (refStatus && refStatus->type == json::Value::Type::String &&
        refStatus->str != batch.status) {
      batchOk = false;
      if (check.mismatches.size() < 32)
        check.mismatches.push_back(batch.batch_id + ": status " + batch.status +
                                   " != reference " + refStatus->str);
    }
    const json::Value* refEval = ref->find("batch_evaluable");
    if (refEval && refEval->type == json::Value::Type::Bool &&
        refEval->boolean != batch.batch_evaluable) {
      batchOk = false;
    }

    if (batch.batch_evaluable) {
      const json::Value* refBrier = ref->find("brier_score");
      if (!sameNumber(batch.brier_score, refBrier, tol, check.max_abs_score_error)) {
        batchOk = false;
        if (check.mismatches.size() < 32)
          check.mismatches.push_back(batch.batch_id + ": brier_score mismatch");
      }
      const json::Value* refQuality = ref->find("quality_score");
      if (!sameNumber(batch.quality_score, refQuality, tol,
                      check.max_abs_quality_error)) {
        batchOk = false;
        if (check.mismatches.size() < 32)
          check.mismatches.push_back(batch.batch_id + ": quality_score mismatch");
      }

      std::unordered_map<int, const json::Value*> refCats;
      if (const json::Value* cats = ref->find("categories");
          cats && cats->type == json::Value::Type::Array) {
        for (const auto& c : cats->arr) {
          if (const auto* idx = c.find("category_index"))
            refCats[idx->asInt(-1)] = &c;
        }
      }
      for (const auto& cat : batch.category_results) {
        auto it = refCats.find(cat.index);
        if (it == refCats.end() || !it->second) continue;
        const json::Value* rc = it->second;
        const json::Value* refEvalFlag = rc->find("evaluable");
        if (refEvalFlag && refEvalFlag->type == json::Value::Type::Bool &&
            refEvalFlag->boolean != cat.evaluable) {
          batchOk = false;
          if (check.mismatches.size() < 32)
            check.mismatches.push_back(batch.batch_id + ": category " +
                                        std::to_string(cat.index) + " evaluable flag");
        }
        if (!cat.evaluable) continue;
        if (!sameNumber(cat.brier, rc->find("brier"), tol,
                        check.max_abs_category_brier_error))
          batchOk = false;
        if (!sameNumber(cat.calibration_bias, rc->find("calibration_bias"), tol,
                        check.max_abs_calibration_error))
          batchOk = false;
        if (!sameNumber(cat.interval_low, rc->find("interval_low"), tol,
                        check.max_abs_interval_error))
          batchOk = false;
        if (!sameNumber(cat.interval_high, rc->find("interval_high"), tol,
                        check.max_abs_interval_error))
          batchOk = false;
      }

      std::unordered_map<long long, const json::Value*> refMerges;
      if (const json::Value* merges = ref->find("merges");
          merges && merges->type == json::Value::Type::Array) {
        for (const auto& m : merges->arr) {
          int a = m.find("a") ? m.find("a")->asInt(-1) : -1;
          int b = m.find("b") ? m.find("b")->asInt(-1) : -1;
          if (a >= 0 && b >= 0) refMerges[(static_cast<long long>(a) << 16) | b] = &m;
        }
      }
      for (const auto& m : batch.merges) {
        long long key = (static_cast<long long>(m.a) << 16) | m.b;
        auto it = refMerges.find(key);
        if (it == refMerges.end() || !it->second) continue;
        const json::Value* rm = it->second;
        if (!sameNumber(m.merged_brier, rm->find("merged_brier"), tol,
                        check.max_abs_merge_error))
          batchOk = false;
        if (!sameNumber(m.merged_quality, rm->find("merged_quality"), tol,
                        check.max_abs_merge_error))
          batchOk = false;
        const json::Value* refWithin = rm->find("within_bounds");
        if (refWithin && refWithin->type == json::Value::Type::Bool &&
            refWithin->boolean != m.within_bounds) {
          batchOk = false;
        }
      }
    }
    if (batchOk) ++check.matched_batches;
    else {
      ++check.mismatch_batches;
      if (check.mismatches.size() < 32 &&
          std::find(check.mismatches.begin(), check.mismatches.end(),
                    batch.batch_id + ": comparison failed") == check.mismatches.end()) {
        check.mismatches.push_back(batch.batch_id + ": comparison failed");
      }
    }
  }
  return check;
}

ManualReviewCheck compareManualReviews(const std::vector<core::BatchResult>& batches,
                                       const std::string& path) {
  ManualReviewCheck check;
  if (path.empty()) return check;
  std::string text = core::readTextFile(path);
  json::Value root = json::parse(text);
  check.enabled = true;

  const json::Value* reviews = root.find("reviews");
  if (!reviews || reviews->type != json::Value::Type::Array) {
    reviews = root.find("manual_reviews");
  }
  if (!reviews || reviews->type != json::Value::Type::Array) return check;

  std::unordered_map<std::string, const core::BatchResult*> byId;
  for (const auto& b : batches) byId[b.batch_id] = &b;

  auto checkCategoryExpectation = [&](const core::BatchResult& b, int index,
                                     bool expected, const std::string& where) {
    ++check.checked;
    if (index < 0 || index >= static_cast<int>(b.category_results.size())) {
      check.mismatches.push_back(where + ": unknown category index " +
                                 std::to_string(index));
      return;
    }
    const auto& cat = b.category_results[index];
    if (cat.evaluable != expected) {
      check.mismatches.push_back(where + ": category " + std::to_string(index) +
                                 " evaluable=" + std::string(cat.evaluable ? "true" : "false") +
                                 " expected " + std::string(expected ? "true" : "false"));
    } else {
      ++check.matched;
    }
  };

  for (const auto& review : reviews->arr) {
    if (review.type != json::Value::Type::Object) continue;
    std::string batchId;
    if (const auto* v = review.find("batch_id")) batchId = v->asString();
    else if (const auto* v = review.find("id")) batchId = v->asString();
    auto it = byId.find(batchId);
    if (it == byId.end()) {
      ++check.checked;
      check.mismatches.push_back(batchId + ": manual review references unknown batch");
      continue;
    }
    const core::BatchResult& b = *it->second;
    std::string where = "review " + batchId;

    if (const auto* expectedStatus = review.find("expected_status");
        expectedStatus && expectedStatus->type == json::Value::Type::String) {
      ++check.checked;
      if (expectedStatus->str == b.status) ++check.matched;
      else check.mismatches.push_back(where + ": status " + b.status +
                                      " expected " + expectedStatus->str);
    }

    if (const auto* cats = review.find("categories");
        cats && cats->type == json::Value::Type::Array) {
      for (const auto& cat : cats->arr) {
        int index = -1;
        if (const auto* idx = cat.find("category_index")) index = idx->asInt(-1);
        if (index < 0) {
          if (const auto* name = cat.find("category")) {
            for (int k = 0; k < static_cast<int>(b.categories.size()); ++k) {
              if (b.categories[k] == name->asString()) index = k;
            }
          }
        }
        const json::Value* expected = cat.find("expected_evaluable");
        if (expected && expected->type == json::Value::Type::Bool) {
          checkCategoryExpectation(b, index, expected->boolean, where);
        }
      }
    }

    const json::Value* flatExpected = review.find("expected_evaluable");
    const json::Value* flatIndex = review.find("category_index");
    if (flatExpected && flatExpected->type == json::Value::Type::Bool && flatIndex) {
      checkCategoryExpectation(b, flatIndex->asInt(-1), flatExpected->boolean, where);
    }
  }
  return check;
}

long double parseScale(const std::string& text) {
  try {
    return std::stold(text);
  } catch (...) {
    throw std::runtime_error("invalid --weight-scale value: " + text);
  }
}

} // namespace

int main(int argc, char** argv) {
  struct timespec t0;
  clock_gettime(CLOCK_MONOTONIC, &t0);

  CliArgs args;
  std::vector<std::string> positional;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto takeValue = [&](const std::string& name) -> std::string {
      if (i + 1 >= argc) throw std::runtime_error("missing value for " + name);
      return argv[++i];
    };
    if (arg == "-h" || arg == "--help") {
      printHelp();
      return 0;
    } else if (arg.rfind("--input=", 0) == 0) {
      args.input = arg.substr(8);
    } else if (arg == "--input") {
      args.input = takeValue(arg);
    } else if (arg.rfind("--output=", 0) == 0) {
      args.output = arg.substr(9);
    } else if (arg == "--output") {
      args.output = takeValue(arg);
    } else if (arg.rfind("--reference=", 0) == 0) {
      args.reference = arg.substr(12);
    } else if (arg == "--reference") {
      args.reference = takeValue(arg);
    } else if (arg.rfind("--manual-reviews=", 0) == 0) {
      args.manual_reviews = arg.substr(18);
    } else if (arg == "--manual-reviews") {
      args.manual_reviews = takeValue(arg);
    } else if (arg.rfind("--weight-scale=", 0) == 0) {
      args.weight_scale = parseScale(arg.substr(15));
    } else if (arg == "--weight-scale") {
      args.weight_scale = parseScale(takeValue(arg));
    } else if (arg == "--quiet") {
      args.quiet = true;
    } else if (arg == "--no-reference") {
      args.load_reference = false;
    } else if (arg == "--no-manual-review") {
      args.load_manual_reviews = false;
    } else if (arg.rfind("-", 0) == 0 && arg.size() > 1) {
      std::cerr << "pigment_eval: unknown option " << arg << "\n";
      printHelp();
      return 2;
    } else {
      positional.push_back(arg);
    }
  }
  if (!positional.empty()) args.input = positional[0];
  if (positional.size() >= 2) args.output = positional[1];

  try {
    if (args.load_reference && args.reference.empty()) {
      std::string candidate = args.input;
      struct stat st;
      if (stat(candidate.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
        candidate += "/reference.json";
      } else {
        candidate = dirOf(args.input) + "/reference.json";
      }
      if (FILE* f = std::fopen(candidate.c_str(), "rb")) {
        std::fclose(f);
        args.reference = candidate;
      }
    }
    if (args.load_manual_reviews && args.manual_reviews.empty()) {
      std::string candidate = args.input;
      struct stat st;
      if (stat(candidate.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
        candidate += "/manual_reviews.json";
      } else {
        candidate = dirOf(args.input) + "/manual_reviews.json";
      }
      if (FILE* f = std::fopen(candidate.c_str(), "rb")) {
        std::fclose(f);
        args.manual_reviews = candidate;
      }
    }

    std::unordered_set<std::string> seenIds;
    seenIds.reserve(200000);

    core::Options options;
    options.weight_scale = static_cast<double>(args.weight_scale);
    options.seen_sample_ids = &seenIds;

    std::vector<core::BatchResult> results;
    results.reserve(512);
    core::forEachBatchInput(args.input, [&](core::BatchInput& input) {
      results.push_back(core::evaluateBatch(input, options));
    });

    core::CorpusStats stats;
    stats.batch_count = static_cast<long long>(results.size());
    for (const auto& b : results) {
      stats.record_count += b.record_count;
      stats.effective_sample_count += b.effective_sample_count;
      stats.duplicate_entry_count += b.duplicate_entry_count;
      stats.exact_duplicate_entry_count += b.exact_duplicate_entry_count;
      stats.cross_batch_repeated_record_count +=
          b.cross_batch_repeated_record_count;
      stats.cross_batch_repeated_unique_id_count +=
          b.cross_batch_repeated_unique_id_count;
      ++stats.status_counts[b.status];
    }
    stats.unique_sample_id_total = static_cast<long long>(seenIds.size());

    ReferenceCheck refCheck;
    if (args.load_reference && !args.reference.empty()) {
      refCheck = compareReference(results, args.reference);
    }
    ManualReviewCheck reviewCheck;
    if (args.load_manual_reviews && !args.manual_reviews.empty()) {
      reviewCheck = compareManualReviews(results, args.manual_reviews);
    }

    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double elapsed =
        static_cast<double>(t1.tv_sec - t0.tv_sec) +
        static_cast<double>(t1.tv_nsec - t0.tv_nsec) / 1e9;

    struct rusage usage;
    long long peakRssKib = 0;
    if (getrusage(RUSAGE_SELF, &usage) == 0) peakRssKib = usage.ru_maxrss;

    std::string json = core::serializeResultJson(
        results, stats, refCheck, reviewCheck, elapsed, peakRssKib,
        args.input, args.output, args.reference, args.manual_reviews,
        args.weight_scale);
    if (!core::writeTextFile(args.output, json)) {
      std::cerr << "pigment_eval: failed to write " << args.output << "\n";
      return 1;
    }

    if (!args.quiet) {
      long long usable = stats.status_counts.count("usable")
                             ? stats.status_counts["usable"]
                             : 0;
      long long review = stats.status_counts.count("review")
                             ? stats.status_counts["review"]
                             : 0;
      long long undet = stats.status_counts.count("undeterminable")
                            ? stats.status_counts["undeterminable"]
                            : 0;
      std::cout << "PIGMENT_EVAL_OK batches=" << results.size()
                << " records=" << stats.record_count
                << " usable=" << usable << " review=" << review
                << " undeterminable=" << undet
                << " ref_mismatch=" << refCheck.mismatch_batches
                << " review_mismatch=" << reviewCheck.mismatches.size()
                << " elapsed=" << elapsed << "s"
                << " peak_rss=" << static_cast<double>(peakRssKib) / 1024.0
                << "MiB output=" << args.output << "\n";
      for (const auto& m : refCheck.mismatches) std::cerr << "REF_MISMATCH " << m << "\n";
      for (const auto& m : reviewCheck.mismatches) std::cerr << "REVIEW_MISMATCH " << m << "\n";
    }

    if (refCheck.enabled && refCheck.mismatch_batches > 0) return 3;
    if (reviewCheck.enabled && !reviewCheck.mismatches.empty()) return 4;
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "pigment_eval: error: " << ex.what() << "\n";
    return 1;
  }
}
