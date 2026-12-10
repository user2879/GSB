#include "pigment/core.hpp"
#include "pigment/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace fs = std::filesystem;

namespace pigment::core {

namespace {

constexpr double kIntervalZ = 1.959963984540054;

bool finiteLd(long double x) { return std::isfinite(x); }

long double clampLd(long double x, long double lo, long double hi) {
  if (x < lo) return lo;
  if (x > hi) return hi;
  return x;
}

std::string numJson(double x, int precision = 17) {
  if (!std::isfinite(x)) return "null";
  char buf[40];
  int n = std::snprintf(buf, sizeof(buf), "%.*g", precision, x);
  if (n <= 0) return "0";
  return std::string(buf, static_cast<size_t>(n));
}

std::string jsonString(const std::string& s) {
  std::string out;
  pigment::json::quote(out, s);
  return out;
}

const pigment::json::Value* pickField(const pigment::json::Value& v,
                                     std::initializer_list<const char*> keys) {
  if (v.type != pigment::json::Value::Type::Object) return nullptr;
  for (const char* key : keys) {
    if (const auto* child = v.find(key)) return child;
  }
  return nullptr;
}

std::string fieldString(const pigment::json::Value& v,
                        std::initializer_list<const char*> keys,
                        const std::string& fallback = {}) {
  const auto* child = pickField(v, keys);
  return child ? child->asString(fallback) : fallback;
}

double parseNumberLoose(const std::string& text) {
  try {
    size_t used = 0;
    double value = std::stod(text, &used);
    if (used == 0) return 0.0;
    return value;
  } catch (...) {
    return 0.0;
  }
}

int resolveLabel(const pigment::json::Value& labelValue,
                 const std::vector<std::string>& categories) {
  if (labelValue.type == pigment::json::Value::Type::Number) {
    return labelValue.asInt(-1);
  }
  if (labelValue.type == pigment::json::Value::Type::Bool) {
    return labelValue.boolean ? 1 : 0;
  }
  if (labelValue.type == pigment::json::Value::Type::String) {
    const std::string& text = labelValue.str;
    try {
      size_t used = 0;
      int parsed = std::stoi(text, &used);
      if (used == text.size()) return parsed;
    } catch (...) {
    }
    for (size_t i = 0; i < categories.size(); ++i) {
      if (categories[i] == text) return static_cast<int>(i);
    }
  }
  return -1;
}

std::vector<double> extractProbabilities(const pigment::json::Value& record,
                                         int expectedK) {
  const pigment::json::Value* p = pickField(
      record, {"probabilities", "probs", "probability", "prob", "p",
               "distribution", "prediction", "predictions", "scores", "q"});
  std::vector<double> result;
  if (!p) return result;
  if (p->type == pigment::json::Value::Type::Array) {
    result.reserve(p->arr.size());
    for (const auto& item : p->arr) {
      result.push_back(static_cast<double>(item.asNumber(0.0L)));
    }
  } else if (p->type == pigment::json::Value::Type::Object) {
    for (const auto& [key, child] : p->obj) {
      (void)key;
      result.push_back(static_cast<double>(child.asNumber(0.0L)));
    }
  } else if (p->type == pigment::json::Value::Type::String) {
    std::istringstream iss(p->str);
    std::string token;
    while (iss >> token) result.push_back(parseNumberLoose(token));
  }
  if (expectedK > 0 && static_cast<int>(result.size()) != expectedK) {
    // Keep whatever was parsed; caller validates length.
  }
  return result;
}

std::string recordSignature(const Record& r) {
  std::string sig;
  sig.reserve(r.sample_id.size() + 40 + r.probs.size() * sizeof(double));
  sig.append(r.sample_id);
  sig.push_back('|');
  sig.append(reinterpret_cast<const char*>(&r.label), sizeof(r.label));
  sig.push_back('|');
  sig.append(reinterpret_cast<const char*>(&r.weight), sizeof(r.weight));
  for (double prob : r.probs) {
    sig.push_back('|');
    sig.append(reinterpret_cast<const char*>(&prob), sizeof(prob));
  }
  return sig;
}

bool hasSuffix(const std::string& name, const std::string& suffix) {
  return name.size() >= suffix.size() &&
         name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool isHiddenOrMetaFile(const std::string& name) {
  if (name.empty() || name[0] == '.') return true;
  static const std::unordered_set<std::string> meta = {
      "reference.json", "independent.json", "reference_scores.json",
      "manual_reviews.json", "reviews.json", "manual-review.json",
      "manifest.json", "result.json", "report.json",
      "acceptance-report.json"};
  if (meta.count(name) != 0) return true;
  if (!hasSuffix(name, ".json")) return false;
  if (name.rfind("result", 0) == 0) return true;
  if (name.rfind("scale-", 0) == 0) return true;
  if (name.rfind("reference", 0) == 0) return true;
  if (name.find("manual_review") != std::string::npos) return true;
  if (name.find("review") != std::string::npos && name != "reviews.json") return true;
  if (name == "reviews.json") return true;
  return false;
}

bool isSkippedDirectory(const std::string& name) {
  static const std::unordered_set<std::string> skipped = {
      "build", "build-local", "build-make", "output", "outputs", "results",
      "__pycache__", ".git", "node_modules"};
  return skipped.count(name) != 0;
}

void collectJsonLikeFiles(const std::string& dir, std::vector<std::string>& out) {
  DIR* handle = opendir(dir.c_str());
  if (!handle) return;
  struct dirent* entry;
  while ((entry = readdir(handle)) != nullptr) {
    std::string name = entry->d_name;
    if (name == "." || name == ".." || name[0] == '.') continue;
    std::string full = dir + "/" + name;
    struct stat st;
    if (stat(full.c_str(), &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      if (!isSkippedDirectory(name)) collectJsonLikeFiles(full, out);
    } else if (S_ISREG(st.st_mode) &&
               (hasSuffix(name, ".json") || hasSuffix(name, ".jsonl") ||
                hasSuffix(name, ".ndjson")) &&
               !isHiddenOrMetaFile(name)) {
      out.push_back(full);
    }
  }
  closedir(handle);
}

} // namespace

std::string readTextFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("cannot open file: " + path);
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

bool writeTextFile(const std::string& path, const std::string& text) {
  fs::path p(path);
  if (p.has_parent_path()) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  return static_cast<bool>(out);
}

std::vector<std::string> discoverBatchFiles(const std::string& input_path) {
  std::vector<std::string> files;
  struct stat st;
  if (stat(input_path.c_str(), &st) != 0) {
    throw std::runtime_error("input path not found: " + input_path);
  }
  if (S_ISREG(st.st_mode)) {
    files.push_back(input_path);
    return files;
  }
  if (!S_ISDIR(st.st_mode)) {
    throw std::runtime_error("input is neither file nor directory: " + input_path);
  }
  collectJsonLikeFiles(input_path, files);
  std::sort(files.begin(), files.end());
  return files;
}

BatchInput parseBatchJsonText(const std::string& text, const std::string& source) {
  pigment::json::Value root = pigment::json::parse(text);
  BatchInput input;
  input.source_file = source;

  const pigment::json::Value* batchObject = &root;
  const pigment::json::Value* wrapped = pickField(
      root, {"batch", "batch_data", "data", "record_batch"});
  if (root.type == pigment::json::Value::Type::Object && wrapped &&
      wrapped->type == pigment::json::Value::Type::Object &&
      pickField(*wrapped, {"records", "samples", "items", "rows"})) {
    batchObject = wrapped;
  }

  input.batch_id = fieldString(*batchObject, {"batch_id", "id", "batchId", "name"},
                              fs::path(source).stem().string());
  const auto* orderValue = pickField(*batchObject,
                                     {"order", "index", "batch_index", "batchIndex",
                                      "sequence", "seq", "position"});
  if (orderValue) input.order = orderValue->asInt(0);

  const pigment::json::Value* cats = pickField(
      *batchObject, {"categories", "classes", "category_names", "labels",
                     "material_categories", "class_names"});
  if (cats && cats->type == pigment::json::Value::Type::Array) {
    for (const auto& item : cats->arr) {
      if (item.type == pigment::json::Value::Type::String) {
        input.categories.push_back(item.str);
      } else {
        input.categories.push_back(item.asString());
      }
    }
  }

  const auto* scaleValue = pickField(*batchObject,
                                     {"weight_scale", "weight_constant",
                                      "batch_weight_scale", "constant"});
  if (scaleValue) input.metadata_weight_scale = static_cast<double>(scaleValue->asNumber(1.0L));

  const pigment::json::Value* recordsValue = pickField(
      *batchObject, {"records", "samples", "items", "rows", "entries", "data"});
  if (!recordsValue || recordsValue->type != pigment::json::Value::Type::Array) {
    throw std::runtime_error("no records array in batch: " + source);
  }

  int inferredK = static_cast<int>(input.categories.size());
  for (const auto& rv : recordsValue->arr) {
    std::vector<double> probs = extractProbabilities(rv, inferredK);
    if (static_cast<int>(probs.size()) > inferredK) inferredK = static_cast<int>(probs.size());
  }
  if (input.categories.empty()) {
    for (int k = 0; k < inferredK; ++k) {
      input.categories.push_back("class_" + std::to_string(k));
    }
  }

  size_t rowIndex = 0;
  for (const auto& rv : recordsValue->arr) {
    Record record;
    const auto* idValue = pickField(rv, {"sample_id", "sampleId", "id", "sample",
                                         "record_id", "uid"});
    if (idValue && idValue->type != pigment::json::Value::Type::Null) {
      record.sample_id = idValue->asString();
    }
    if (record.sample_id.empty()) {
      record.sample_id = "__row_" + std::to_string(rowIndex);
    }
    record.probs = extractProbabilities(rv, static_cast<int>(input.categories.size()));
    const auto* labelValue = pickField(rv, {"label", "true_label", "trueLabel",
                                            "category", "true_category", "y",
                                            "target", "ground_truth", "class"});
    if (labelValue) record.label = resolveLabel(*labelValue, input.categories);
    const auto* weightValue = pickField(rv, {"weight", "sample_weight", "sampleWeight",
                                             "w", "importance", "count_weight"});
    if (weightValue && weightValue->type != pigment::json::Value::Type::Null) {
      record.weight = static_cast<double>(weightValue->asNumber(1.0L));
      record.weight_present = true;
    } else {
      record.weight = 1.0L;
      record.weight_present = false;
    }
    input.records.push_back(std::move(record));
    ++rowIndex;
  }
  return input;
}

void forEachBatchInput(const std::string& input_path,
                        const std::function<void(BatchInput&)>& emit) {
  std::vector<std::string> files = discoverBatchFiles(input_path);

  auto ingestText = [&](const std::string& text, const std::string& source) {
    size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return;
    char head = text[first];
    if (head == '[' || head == '{') {
      if (hasSuffix(source, ".jsonl") || hasSuffix(source, ".ndjson")) {
        std::istringstream iss(text);
        std::string line;
        int lineNo = 0;
        while (std::getline(iss, line)) {
          ++lineNo;
          size_t p = line.find_first_not_of(" \t\r\n");
          if (p == std::string::npos) continue;
          try {
            BatchInput batch = parseBatchJsonText(
                line, source + "#line" + std::to_string(lineNo));
            emit(batch);
          } catch (const std::exception& ex) {
            throw std::runtime_error(source + ":" + std::to_string(lineNo) + ": " + ex.what());
          }
        }
        return;
      }
      pigment::json::Value root = pigment::json::parse(text);
      if (root.type == pigment::json::Value::Type::Array) {
        for (size_t i = 0; i < root.arr.size(); ++i) {
          std::string itemText = pigment::json::dump(root.arr[i]);
          BatchInput batch = parseBatchJsonText(
              itemText, source + "#item" + std::to_string(i + 1));
          emit(batch);
        }
      } else {
        BatchInput batch = parseBatchJsonText(text, source);
        emit(batch);
      }
    } else {
      std::istringstream iss(text);
      std::string line;
      int lineNo = 0;
      while (std::getline(iss, line)) {
        ++lineNo;
        size_t p = line.find_first_not_of(" \t\r\n");
        if (p == std::string::npos) continue;
        BatchInput batch = parseBatchJsonText(
            line, source + "#line" + std::to_string(lineNo));
        emit(batch);
      }
    }
  };

  size_t emitted = 0;
  for (const auto& file : files) {
    try {
      std::string text = readTextFile(file);
      ingestText(text, file);
    } catch (const std::exception& ex) {
      throw std::runtime_error("failed to load " + file + ": " + ex.what());
    }
  }
  (void)emitted;
}

std::vector<BatchInput> loadBatchInputs(const std::string& input_path) {
  std::vector<BatchInput> batches;
  forEachBatchInput(input_path, [&](BatchInput& batch) {
    batches.push_back(std::move(batch));
  });
  std::sort(batches.begin(), batches.end(),
            [](const BatchInput& a, const BatchInput& b) {
              if (a.order != b.order) return a.order < b.order;
              if (a.batch_id != b.batch_id) return a.batch_id < b.batch_id;
              return a.source_file < b.source_file;
            });
  for (size_t i = 0; i < batches.size(); ++i) {
    if (batches[i].order == 0) batches[i].order = static_cast<int>(i + 1);
  }
  return batches;
}

BatchResult evaluateBatch(const BatchInput& input, const Options& options) {
  BatchResult result;
  result.batch_id = input.batch_id;
  result.order = input.order;
  result.source_file = input.source_file;
  result.categories = input.categories;
  result.category_count = static_cast<int>(input.categories.size());
  result.weight_scale_applied = options.weight_scale;
  result.record_count = static_cast<long long>(input.records.size());

  const int K = result.category_count;
  std::vector<long long> support(K, 0);
  std::vector<double> classWeight(K, 0.0);
  std::vector<double> catBrierAcc(K, 0.0);
  std::vector<double> catBiasAcc(K, 0.0);
  std::vector<double> classCondAcc(K, 0.0);
  std::vector<std::vector<double>> crossAcc(K, std::vector<double>(K, 0.0));
  std::vector<std::vector<double>> pairCondAcc(K, std::vector<double>(K, 0.0));

  std::unordered_map<std::string, long long> idCounts;
  idCounts.reserve(input.records.size() * 2 + 1);
  std::unordered_set<std::string> signatures;
  signatures.reserve(input.records.size() * 2 + 1);
  std::unordered_set<std::string> crossUnique;
  crossUnique.reserve(64);

  double weightSum = 0.0;
  double weightSquareSum = 0.0;
  double globalBrierAcc = 0.0;
  long long positiveWeightRecords = 0;
  long long zeroWeightRecords = 0;
  long long extremeRecords = 0;
  bool weightNonFinite = false;
  bool inputInvalid = false;
  std::string invalidReason;

  std::vector<double> firstProbs;
  bool constant = true;
  bool firstVector = true;

  for (size_t i = 0; i < input.records.size(); ++i) {
    const Record& record = input.records[i];
    const std::string keyId = record.sample_id.empty()
                                  ? ("__row_" + std::to_string(i))
                                  : record.sample_id;
    ++idCounts[keyId];
    signatures.insert(recordSignature(record));

    if (options.seen_sample_ids != nullptr && !record.sample_id.empty() &&
        options.seen_sample_ids->count(record.sample_id) != 0) {
      ++result.cross_batch_repeated_record_count;
      crossUnique.insert(record.sample_id);
    }

    double effectiveWeight = record.weight * options.weight_scale;
    if (!std::isfinite(effectiveWeight)) weightNonFinite = true;
    if (effectiveWeight == 0.0) {
      ++zeroWeightRecords;
    } else if (effectiveWeight > 0.0 && std::isfinite(effectiveWeight)) {
      ++positiveWeightRecords;
      weightSum += effectiveWeight;
      weightSquareSum += effectiveWeight * effectiveWeight;
    }

    bool extreme = false;
    for (double prob : record.probs) {
      if (prob == 0.0 || prob == 1.0) extreme = true;
    }
    if (extreme) ++extremeRecords;

    if (firstVector) {
      firstProbs = record.probs;
      firstVector = false;
    } else if (record.probs.size() != firstProbs.size()) {
      constant = false;
    } else {
      for (size_t k = 0; k < record.probs.size(); ++k) {
        if (record.probs[k] != firstProbs[k]) {
          constant = false;
          break;
        }
      }
    }

    if (static_cast<int>(record.probs.size()) != K || record.label < 0 ||
        record.label >= K) {
      inputInvalid = true;
      if (invalidReason.empty()) invalidReason = "invalid_probability_or_label";
      continue;
    }
    for (double prob : record.probs) {
      if (!std::isfinite(prob)) {
        inputInvalid = true;
        invalidReason = "non_finite_probability";
      }
    }

    int y = record.label;
    if (y >= 0 && y < K) ++support[y];

    if (!(effectiveWeight > 0.0 && std::isfinite(effectiveWeight))) continue;

    std::vector<double> residual(K);
    double recordBrier = 0.0;
    for (int k = 0; k < K; ++k) {
      double prob = record.probs[k];
      double yk = (k == y) ? 1.0 : 0.0;
      residual[k] = prob - yk;
      double sq = residual[k] * residual[k];
      recordBrier += sq;
      catBrierAcc[k] += effectiveWeight * sq;
      catBiasAcc[k] += effectiveWeight * residual[k];
      if (k == y) {
        double miss = 1.0 - prob;
        classCondAcc[k] += effectiveWeight * miss * miss;
        classWeight[k] += effectiveWeight;
      }
    }
    globalBrierAcc += effectiveWeight * recordBrier;

    for (int a = 0; a < K; ++a) {
      for (int b = a + 1; b < K; ++b) {
        crossAcc[a][b] += effectiveWeight * residual[a] * residual[b];
        if (y == a || y == b) {
          double q = record.probs[a] + record.probs[b];
          double mergedMiss = 1.0 - q;
          pairCondAcc[a][b] += effectiveWeight * mergedMiss * mergedMiss;
        }
      }
    }
  }

  if (options.seen_sample_ids != nullptr) {
    for (const auto& [id, count] : idCounts) {
      if (id.rfind("__row_", 0) != 0) options.seen_sample_ids->insert(id);
    }
  }

  result.effective_sample_count = static_cast<long long>(idCounts.size());
  result.duplicate_entry_count = result.record_count - result.effective_sample_count;
  result.exact_duplicate_entry_count =
      result.record_count - static_cast<long long>(signatures.size());
  result.cross_batch_repeated_unique_id_count =
      static_cast<long long>(crossUnique.size());
  result.positive_weight_record_count = positiveWeightRecords;
  result.zero_weight_record_count = zeroWeightRecords;
  result.extreme_probability_records = extremeRecords;
  result.probability_constant = constant && result.record_count > 0;
  result.discrimination = result.probability_constant ? "indistinguishable"
                                                      : "discriminable";
  result.weight_sum = weightSum;
  result.weight_sum_finite = finiteLd(weightSum) && !weightNonFinite;

  if (inputInvalid) {
    result.batch_evaluable = false;
    result.status = "undeterminable";
    result.reasons.push_back(invalidReason);
    result.error = invalidReason;
    for (int k = 0; k < K; ++k) {
      CategoryResult cr;
      cr.index = k;
      cr.name = input.categories[k];
      cr.support_count = support[k];
      cr.evaluable = false;
      cr.reason = "batch_input_invalid";
      result.category_results.push_back(cr);
    }
    return result;
  }

  if (!result.weight_sum_finite || !(weightSum > 0.0L)) {
    result.batch_evaluable = false;
    result.status = "undeterminable";
    if (!result.weight_sum_finite) {
      result.reasons.push_back("nonfinite_weight_sum");
      result.error = "non_finite_weight_sum";
    } else {
      result.reasons.push_back("zero_weight_sum");
      result.error = "zero_weight_sum";
    }
    for (int k = 0; k < K; ++k) {
      CategoryResult cr;
      cr.index = k;
      cr.name = input.categories[k];
      cr.support_count = support[k];
      cr.evaluable = false;
      cr.reason = result.error;
      result.category_results.push_back(cr);
    }
    return result;
  }

  result.batch_evaluable = true;
  const double W = weightSum;
  const double W2 = weightSquareSum;
  result.brier_score = clampLd(globalBrierAcc / W, 0.0L, 2.0L);
  result.quality_score = clampLd(1.0L - result.brier_score / 2.0L, 0.0L, 1.0L);

  bool hasSparse = false;
  for (int k = 0; k < K; ++k) {
    CategoryResult cr;
    cr.index = k;
    cr.name = input.categories[k];
    cr.support_count = support[k];
    cr.class_weight = classWeight[k];

    if (support[k] == 0) {
      cr.evaluable = false;
      cr.reason = "support_zero";
      hasSparse = true;
    } else if (support[k] == 1) {
      cr.evaluable = false;
      cr.reason = "support_one";
      hasSparse = true;
    } else if (!(classWeight[k] > 0.0L)) {
      cr.evaluable = false;
      cr.reason = "zero_class_weight";
      hasSparse = true;
    } else {
      cr.evaluable = true;
      cr.brier = catBrierAcc[k] / W;
      cr.calibration_bias = catBiasAcc[k] / W;
      long double variance = cr.brier - cr.calibration_bias * cr.calibration_bias;
      if (variance < 0.0L) variance = 0.0L;
      long double nEff = (W2 > 0.0L) ? (W * W / W2) : 1.0L;
      if (nEff < 1.0L) nEff = 1.0L;
      long double se = std::sqrt(variance / nEff);
      cr.interval_low = clampLd(cr.calibration_bias -
                                    static_cast<long double>(options.interval_z) * se,
                                -1.0L, 1.0L);
      cr.interval_high = clampLd(cr.calibration_bias +
                                     static_cast<long double>(options.interval_z) * se,
                                 -1.0L, 1.0L);
      cr.class_conditional_score =
          clampLd(1.0L - classCondAcc[k] / classWeight[k], 0.0L, 1.0L);
    }
    result.category_results.push_back(cr);
  }

  if (hasSparse) result.reasons.push_back("non_evaluable_category");
  if (result.probability_constant) result.reasons.push_back("probability_constant");
  if (W < options.tiny_weight_sum) result.reasons.push_back("tiny_weight_sum");
  if (extremeRecords > 0) result.reasons.push_back("extreme_probability_records");

  bool mergeViolation = false;
  for (int a = 0; a < K; ++a) {
    for (int b = a + 1; b < K; ++b) {
      MergeResult mr;
      mr.a = a;
      mr.b = b;
      mr.a_name = input.categories[a];
      mr.b_name = input.categories[b];
      mr.support_a = support[a];
      mr.support_b = support[b];
      mr.class_weight_a = classWeight[a];
      mr.class_weight_b = classWeight[b];
      mr.pair_score_a = result.category_results[a].class_conditional_score;
      mr.pair_score_b = result.category_results[b].class_conditional_score;

      long double mergedComponent =
          catBrierAcc[a] + catBrierAcc[b] + 2.0L * crossAcc[a][b];
      mr.merged_brier = clampLd(
          (globalBrierAcc - catBrierAcc[a] - catBrierAcc[b] + mergedComponent) / W,
          0.0L, 2.0L);
      mr.merged_quality = clampLd(1.0L - mr.merged_brier / 2.0L, 0.0L, 1.0L);

      long double pairW = classWeight[a] + classWeight[b];
      if (pairW > 0.0L) {
        mr.bound_available = true;
        mr.merged_pair_quality =
            clampLd(1.0L - pairCondAcc[a][b] / pairW, 0.0L, 1.0L);
        long double weightedSum = 0.0L;
        long double weightDen = 0.0L;
        if (classWeight[a] > 0.0L) {
          weightedSum += classWeight[a] * mr.pair_score_a;
          weightDen += classWeight[a];
        }
        if (classWeight[b] > 0.0L) {
          weightedSum += classWeight[b] * mr.pair_score_b;
          weightDen += classWeight[b];
        }
        mr.weighted_bound_low =
            weightDen > 0.0L ? weightedSum / weightDen : 0.0L;
        mr.bound_high = 1.0L;
        mr.within_bounds =
            mr.merged_pair_quality >= mr.weighted_bound_low - 1e-12L &&
            mr.merged_pair_quality <= mr.bound_high + 1e-12L;
        mr.violation = !mr.within_bounds;
        if (mr.violation) mergeViolation = true;
      } else {
        // Neither class has any positive-weight true member: the class
        // conditional bound is undefined, not a violation.
        mr.bound_available = false;
        mr.within_bounds = true;
        mr.violation = false;
      }

      for (int k = 0; k < K; ++k) {
        if (k != a && k != b) mr.unchanged_indices.push_back(k);
      }
      result.merges.push_back(mr);
    }
  }
  if (mergeViolation) result.reasons.push_back("merge_violation");

  bool needsReview = hasSparse || result.probability_constant ||
                     W < options.tiny_weight_sum || mergeViolation;
  result.status = needsReview ? "review" : "usable";
  return result;
}

namespace {

void appendBatchJson(std::string& out, const BatchResult& b, bool withReference) {
  (void)withReference;
  out += "    {\n";
  out += "      \"batch_id\": " + jsonString(b.batch_id) + ",\n";
  out += "      \"order\": " + std::to_string(b.order) + ",\n";
  out += "      \"source_file\": " + jsonString(b.source_file) + ",\n";
  out += "      \"category_count\": " + std::to_string(b.category_count) + ",\n";
  out += "      \"categories\": [";
  for (size_t i = 0; i < b.categories.size(); ++i) {
    if (i) out += ", ";
    out += jsonString(b.categories[i]);
  }
  out += "],\n";

  out += "      \"record_count\": " + std::to_string(b.record_count) + ",\n";
  out += "      \"effective_sample_count\": " + std::to_string(b.effective_sample_count) +
         ",\n";
  out += "      \"duplicate_entry_count\": " + std::to_string(b.duplicate_entry_count) +
         ",\n";
  out += "      \"exact_duplicate_entry_count\": " +
         std::to_string(b.exact_duplicate_entry_count) + ",\n";
  out += "      \"cross_batch_repeated_record_count\": " +
         std::to_string(b.cross_batch_repeated_record_count) + ",\n";
  out += "      \"cross_batch_repeated_unique_id_count\": " +
         std::to_string(b.cross_batch_repeated_unique_id_count) + ",\n";
  out += "      \"positive_weight_record_count\": " +
         std::to_string(b.positive_weight_record_count) + ",\n";
  out += "      \"zero_weight_record_count\": " +
         std::to_string(b.zero_weight_record_count) + ",\n";
  out += "      \"extreme_probability_records\": " +
         std::to_string(b.extreme_probability_records) + ",\n";
  out += "      \"probability_constant\": " +
         std::string(b.probability_constant ? "true" : "false") + ",\n";
  out += "      \"discrimination\": " + jsonString(b.discrimination) + ",\n";
  out += "      \"weight_scale_applied\": " + numJson(b.weight_scale_applied) + ",\n";
  out += "      \"weight_sum\": " + (b.batch_evaluable ? numJson(b.weight_sum) : "null") +
         ",\n";
  out += "      \"weight_sum_finite\": " +
         std::string(b.weight_sum_finite ? "true" : "false") + ",\n";
  out += "      \"batch_evaluable\": " +
         std::string(b.batch_evaluable ? "true" : "false") + ",\n";
  out += "      \"status\": " + jsonString(b.status) + ",\n";
  out += "      \"reasons\": [";
  for (size_t i = 0; i < b.reasons.size(); ++i) {
    if (i) out += ", ";
    out += jsonString(b.reasons[i]);
  }
  out += "],\n";
  if (!b.error.empty()) out += "      \"error\": " + jsonString(b.error) + ",\n";

  out += "      \"brier_score\": " +
         (b.batch_evaluable ? numJson(b.brier_score, 20) : std::string("null")) + ",\n";
  out += "      \"quality_score\": " +
         (b.batch_evaluable ? numJson(b.quality_score, 20) : std::string("null")) + ",\n";

  out += "      \"categories_detail\": [\n";
  for (size_t i = 0; i < b.category_results.size(); ++i) {
    const CategoryResult& c = b.category_results[i];
    out += "        {";
    out += "\"category_index\": " + std::to_string(c.index);
    out += ", \"category\": " + jsonString(c.name);
    out += ", \"support_count\": " + std::to_string(c.support_count);
    out += ", \"evaluable\": " + std::string(c.evaluable ? "true" : "false");
    out += ", \"reason\": " +
           (c.evaluable ? std::string("null") : jsonString(c.reason));
    if (c.evaluable) {
      out += ", \"brier\": " + numJson(c.brier, 20);
      out += ", \"calibration_bias\": " + numJson(c.calibration_bias, 20);
      out += ", \"interval_low\": " + numJson(c.interval_low, 20);
      out += ", \"interval_high\": " + numJson(c.interval_high, 20);
      out += ", \"class_weight\": " + numJson(c.class_weight, 20);
      out += ", \"class_conditional_score\": " + numJson(c.class_conditional_score, 20);
    } else {
      out += ", \"brier\": null, \"calibration_bias\": null";
      out += ", \"interval_low\": null, \"interval_high\": null";
      out += ", \"class_weight\": " + numJson(c.class_weight, 20);
      out += ", \"class_conditional_score\": null";
    }
    out += "}";
    if (i + 1 < b.category_results.size()) out += ",";
    out += "\n";
  }
  out += "      ],\n";

  out += "      \"merges\": [";
  if (!b.batch_evaluable || b.merges.empty()) {
    out += "]";
  } else {
    out += "\n";
    for (size_t i = 0; i < b.merges.size(); ++i) {
      const MergeResult& m = b.merges[i];
      out += "        {";
      out += "\"a\": " + std::to_string(m.a);
      out += ", \"b\": " + std::to_string(m.b);
      out += ", \"a_name\": " + jsonString(m.a_name);
      out += ", \"b_name\": " + jsonString(m.b_name);
      out += ", \"support_a\": " + std::to_string(m.support_a);
      out += ", \"support_b\": " + std::to_string(m.support_b);
      out += ", \"class_weight_a\": " + numJson(m.class_weight_a, 20);
      out += ", \"class_weight_b\": " + numJson(m.class_weight_b, 20);
      const std::string pairA = m.bound_available ? numJson(m.pair_score_a, 20) : std::string("null");
      const std::string pairB = m.bound_available ? numJson(m.pair_score_b, 20) : std::string("null");
      const std::string pairQ = m.bound_available ? numJson(m.merged_pair_quality, 20) : std::string("null");
      const std::string boundLow = m.bound_available ? numJson(m.weighted_bound_low, 20) : std::string("null");
      out += ", \"pair_score_a\": " + pairA;
      out += ", \"pair_score_b\": " + pairB;
      out += ", \"merged_pair_quality\": " + pairQ;
      out += ", \"weighted_bound_low\": " + boundLow;
      out += ", \"bound_high\": " + numJson(m.bound_high, 20);
      out += ", \"bound_available\": " + std::string(m.bound_available ? "true" : "false");
      out += ", \"within_bounds\": " + std::string(m.within_bounds ? "true" : "false");
      out += ", \"violation\": " + std::string(m.violation ? "true" : "false");
      out += ", \"merged_brier\": " + numJson(m.merged_brier, 20);
      out += ", \"merged_quality\": " + numJson(m.merged_quality, 20);
      out += ", \"unchanged_category_indices\": [";
      for (size_t k = 0; k < m.unchanged_indices.size(); ++k) {
        if (k) out += ", ";
        out += std::to_string(m.unchanged_indices[k]);
      }
      out += "]}";
      if (i + 1 < b.merges.size()) out += ",";
      out += "\n";
    }
    out += "      ]";
  }
  out += "\n    }";
}

void appendQueue(std::string& out, const std::vector<BatchResult>& batches) {
  out += "  \"review_queue\": {\n";
  out += "    \"non_evaluable_categories\": [\n";
  bool first = true;
  for (const auto& b : batches) {
    for (const auto& c : b.category_results) {
      if (c.evaluable) continue;
      if (!first) out += ",\n";
      first = false;
      out += "      {\"batch_id\": " + jsonString(b.batch_id) +
             ", \"order\": " + std::to_string(b.order) +
             ", \"category_index\": " + std::to_string(c.index) +
             ", \"category\": " + jsonString(c.name) +
             ", \"support_count\": " + std::to_string(c.support_count) +
             ", \"reason\": " + jsonString(c.reason) + "}";
    }
  }
  if (!first) out += "\n";
  out += "    ],\n";

  out += "    \"tiny_or_nonfinite_weight_batches\": [\n";
  first = true;
  for (const auto& b : batches) {
    bool flagged = false;
    std::string reason;
    for (const auto& r : b.reasons) {
      if (r == "tiny_weight_sum" || r == "nonfinite_weight_sum" ||
          r == "zero_weight_sum") {
        flagged = true;
        reason = r;
        break;
      }
    }
    if (!flagged) continue;
    if (!first) out += ",\n";
    first = false;
    out += "      {\"batch_id\": " + jsonString(b.batch_id) +
           ", \"order\": " + std::to_string(b.order) +
           ", \"weight_sum\": " + (b.batch_evaluable ? numJson(b.weight_sum, 20) : "null") +
           ", \"reason\": " + jsonString(reason) + "}";
  }
  if (!first) out += "\n";
  out += "    ],\n";

  out += "    \"constant_probability_batches\": [\n";
  first = true;
  for (const auto& b : batches) {
    if (!b.probability_constant) continue;
    if (!first) out += ",\n";
    first = false;
    out += "      {\"batch_id\": " + jsonString(b.batch_id) +
           ", \"order\": " + std::to_string(b.order) +
           ", \"discrimination\": \"indistinguishable\"}";
  }
  if (!first) out += "\n";
  out += "    ],\n";

  out += "    \"extreme_probability_batches\": [\n";
  first = true;
  for (const auto& b : batches) {
    if (b.extreme_probability_records == 0) continue;
    if (!first) out += ",\n";
    first = false;
    out += "      {\"batch_id\": " + jsonString(b.batch_id) +
           ", \"order\": " + std::to_string(b.order) +
           ", \"extreme_probability_records\": " +
           std::to_string(b.extreme_probability_records) + "}";
  }
  if (!first) out += "\n";
  out += "    ],\n";

  out += "    \"merge_violations\": [\n";
  first = true;
  for (const auto& b : batches) {
    for (const auto& m : b.merges) {
      if (!m.violation) continue;
      if (!first) out += ",\n";
      first = false;
      out += "      {\"batch_id\": " + jsonString(b.batch_id) +
             ", \"order\": " + std::to_string(b.order) +
             ", \"a\": " + std::to_string(m.a) +
             ", \"b\": " + std::to_string(m.b) +
             ", \"weighted_bound_low\": " + numJson(m.weighted_bound_low, 20) +
             ", \"merged_pair_quality\": " + numJson(m.merged_pair_quality, 20) + "}";
    }
  }
  if (!first) out += "\n";
  out += "    ]\n";
  out += "  },\n";
}

} // namespace

std::string serializeResultJson(
    const std::vector<BatchResult>& batches,
    const CorpusStats& stats,
    const ReferenceCheck& ref_check,
    const ManualReviewCheck& review_check,
    double elapsed_seconds,
    long long peak_rss_kib,
    const std::string& input_path,
    const std::string& output_path,
    const std::string& reference_path,
    const std::string& manual_review_path,
    long double weight_scale) {
  std::string out;
  out.reserve(batches.size() * 12000 + 4096);
  out += "{\n";
  out += "  \"schema\": \"pigment-eval/1\",\n";
  out += "  \"tool\": \"pigment_eval\",\n";
  out += "  \"cli\": {\n";
  out += "    \"input\": " + jsonString(input_path) + ",\n";
  out += "    \"output\": " + jsonString(output_path) + ",\n";
  out += "    \"reference\": " + jsonString(reference_path) + ",\n";
  out += "    \"manual_reviews\": " + jsonString(manual_review_path) + ",\n";
  out += "    \"weight_scale\": " + numJson(weight_scale, 18) + "\n";
  out += "  },\n";

  long long usable = 0, review = 0, undeterminable = 0;
  for (const auto& b : batches) {
    if (b.status == "usable") ++usable;
    else if (b.status == "review") ++review;
    else ++undeterminable;
  }
  long long sumClasses = usable + review + undeterminable;

  out += "  \"resource\": {\n";
  out += "    \"elapsed_seconds\": " + std::to_string(elapsed_seconds) + ",\n";
  out += "    \"peak_rss_kib\": " + std::to_string(peak_rss_kib) + ",\n";
  out += "    \"peak_rss_mib\": " +
         numJson(static_cast<long double>(peak_rss_kib) / 1024.0L, 6) + ",\n";
  out += "    \"rss_source\": \"getrusage(RUSAGE_SELF).ru_maxrss (Linux KiB)\",\n";
  out += "    \"timer\": \"CLOCK_MONOTONIC\"\n";
  out += "  },\n";

  out += "  \"summary\": {\n";
  out += "    \"batch_count\": " + std::to_string(stats.batch_count) + ",\n";
  out += "    \"record_count\": " + std::to_string(stats.record_count) + ",\n";
  out += "    \"effective_sample_count\": " +
         std::to_string(stats.effective_sample_count) + ",\n";
  out += "    \"duplicate_entry_count\": " +
         std::to_string(stats.duplicate_entry_count) + ",\n";
  out += "    \"exact_duplicate_entry_count\": " +
         std::to_string(stats.exact_duplicate_entry_count) + ",\n";
  out += "    \"cross_batch_repeated_record_count\": " +
         std::to_string(stats.cross_batch_repeated_record_count) + ",\n";
  out += "    \"cross_batch_repeated_unique_id_count\": " +
         std::to_string(stats.cross_batch_repeated_unique_id_count) + ",\n";
  out += "    \"unique_sample_id_across_batches\": " +
         std::to_string(stats.unique_sample_id_total) + ",\n";
  out += "    \"count_closure\": {\n";
  out += "      \"record_count\": " + std::to_string(stats.record_count) + ",\n";
  out += "      \"effective_sample_count\": " +
         std::to_string(stats.effective_sample_count) + ",\n";
  out += "      \"duplicate_entry_count\": " +
         std::to_string(stats.duplicate_entry_count) + ",\n";
  out += "      \"holds\": " +
         std::string(stats.record_count == stats.effective_sample_count +
                                        stats.duplicate_entry_count
                         ? "true"
                         : "false") + "\n";
  out += "    },\n";
  out += "    \"status_counts\": {\"usable\": " + std::to_string(usable) +
         ", \"review\": " + std::to_string(review) +
         ", \"undeterminable\": " + std::to_string(undeterminable) + "},\n";
  out += "    \"classification_counts\": {\n";
  out += "      \"usable\": " + std::to_string(usable) + ",\n";
  out += "      \"review\": " + std::to_string(review) + ",\n";
  out += "      \"undeterminable\": " + std::to_string(undeterminable) + ",\n";
  out += "      \"sum\": " + std::to_string(sumClasses) + ",\n";
  out += "      \"consistent\": " +
         std::string(sumClasses == stats.batch_count ? "true" : "false") + "\n";
  out += "    },\n";
  out += "    \"reference_check\": {\n";
  out += "      \"enabled\": " + std::string(ref_check.enabled ? "true" : "false") + ",\n";
  out += "      \"checked_batches\": " + std::to_string(ref_check.checked_batches) + ",\n";
  out += "      \"matched_batches\": " + std::to_string(ref_check.matched_batches) + ",\n";
  out += "      \"mismatch_batches\": " + std::to_string(ref_check.mismatch_batches) + ",\n";
  out += "      \"max_abs_score_error\": " + numJson(ref_check.max_abs_score_error, 20) +
         ",\n";
  out += "      \"max_abs_quality_error\": " +
         numJson(ref_check.max_abs_quality_error, 20) + ",\n";
  out += "      \"max_abs_calibration_error\": " +
         numJson(ref_check.max_abs_calibration_error, 20) + ",\n";
  out += "      \"max_abs_interval_error\": " +
         numJson(ref_check.max_abs_interval_error, 20) + ",\n";
  out += "      \"max_abs_category_brier_error\": " +
         numJson(ref_check.max_abs_category_brier_error, 20) + ",\n";
  out += "      \"max_abs_merge_error\": " + numJson(ref_check.max_abs_merge_error, 20) +
         ",\n";
  out += "      \"tolerance\": 1e-6\n";
  out += "    },\n";
  out += "    \"manual_review_check\": {\n";
  out += "      \"enabled\": " + std::string(review_check.enabled ? "true" : "false") + ",\n";
  out += "      \"checked\": " + std::to_string(review_check.checked) + ",\n";
  out += "      \"matched\": " + std::to_string(review_check.matched) + ",\n";
  out += "      \"mismatch_count\": " + std::to_string(review_check.mismatches.size()) + "\n";
  out += "    }\n";
  out += "  },\n";

  appendQueue(out, batches);

  out += "  \"classification\": {\n";
  out += "    \"usable\": [";
  bool first = true;
  for (const auto& b : batches) {
    if (b.status != "usable") continue;
    if (!first) out += ", ";
    first = false;
    out += jsonString(b.batch_id);
  }
  out += "],\n    \"review\": [";
  first = true;
  for (const auto& b : batches) {
    if (b.status != "review") continue;
    if (!first) out += ", ";
    first = false;
    out += jsonString(b.batch_id);
  }
  out += "],\n    \"undeterminable\": [";
  first = true;
  for (const auto& b : batches) {
    if (b.status != "undeterminable") continue;
    if (!first) out += ", ";
    first = false;
    out += jsonString(b.batch_id);
  }
  out += "]\n  },\n";

  out += "  \"batches\": [\n";
  for (size_t i = 0; i < batches.size(); ++i) {
    appendBatchJson(out, batches[i], ref_check.enabled);
    if (i + 1 < batches.size()) out += ',';
    out += '\n';
  }
  out += "]\n";
  out += "}\n";
  return out;
}

} // namespace pigment::core
