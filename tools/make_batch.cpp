// Deterministic local batch generator for the blade banded solver contract.
//
//   blade_make_batch <scenario> <output.blb> [seed]
//
// Scenarios: smoke | single | repeat | pathological | small4 | large4 |
//            large7 | mixed
//
// Alongside <output.blb> it writes <output>.expected.json with per-model
// expected solvability and, for small scenarios, <output>.truth.bin holding
// the known true displacement vectors used to build the right-hand sides.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <string>
#include <vector>

#include "batch_format.h"

using namespace blade;

namespace {

class Rng {
 public:
  explicit Rng(std::uint64_t seed) : state_(seed == 0 ? 0x9e3779b97f4a7c15ULL : seed) {}

  std::uint64_t nextU64() {
    std::uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }

  double uniform() {
    return static_cast<double>(nextU64() >> 11) * (1.0 / 9007199254740992.0);
  }

  double range(double low, double high) { return low + (high - low) * uniform(); }

  std::uint32_t uniformInt(std::uint32_t low, std::uint32_t highInclusive) {
    return low + static_cast<std::uint32_t>(
                     nextU64() % static_cast<std::uint64_t>(highInclusive - low + 1));
  }

 private:
  std::uint64_t state_;
};

struct BuiltModel {
  ModelInput model;
  std::vector<double> truth;
  std::string expect = "solved";  // solved | unsolvable
  std::string tag;
  double truth_tol = 1.0e-9;
  bool has_truth = true;
};

std::string modelId(const std::string& prefix, std::uint32_t index) {
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%s-%04u", prefix.c_str(), index);
  return buffer;
}

// Symmetric banded rod/beam chain with a clamped root.  Every generated
// normal matrix is symmetric positive definite: a grounded chain Laplacian
// plus PSD signed edge blocks for the longer band couplings.
BuiltModel makeNormal(std::uint32_t n, std::uint8_t h, std::uint64_t seed,
                      const std::string& id, double stiffness_contrast,
                      bool explicit_weights = false, double truth_tol = 1.0e-9,
                      bool has_truth = true) {
  BuiltModel built;
  built.tag = "normal";
  built.expect = "solved";
  built.truth_tol = truth_tol;
  built.has_truth = has_truth;
  ModelInput& m = built.model;
  m.model_id = id;
  m.node_count = n;
  m.half_width = h;
  m.weight_kind = explicit_weights ? 1 : 0;
  m.coefficient_stride = 2u * h + 1u;
  m.coefficients.assign(static_cast<std::size_t>(n) * m.coefficient_stride, 0.0);
  m.rhs.resize(n);
  m.node_ids.resize(n);
  if (explicit_weights) m.weights.resize(n);
  built.truth.resize(n);

  Rng rng(seed);
  for (std::uint32_t i = 0; i < n; ++i) {
    m.node_ids[i] = static_cast<std::int64_t>(
        1'000'000ULL + (seed % 100000ULL) * 1000ULL + i);
    built.truth[i] =
        std::sin(0.017 * static_cast<double>(seed % 97) + 0.011 * i) * 0.8 +
        0.25 * (rng.uniform() * 2.0 - 1.0);
  }

  auto addEntry = [&](std::uint32_t i, std::uint32_t j, double value) {
    const int k = static_cast<int>(j) - static_cast<int>(i) + static_cast<int>(h);
    m.coefficients[static_cast<std::size_t>(i) * m.coefficient_stride +
                   static_cast<std::size_t>(k)] += value;
  };

  auto edgeStiffness = [&](std::uint32_t edge) {
    const double taper = 1.0 - 0.55 * (static_cast<double>(edge) /
                                       std::max<double>(1.0, static_cast<double>(n - 1)));
    const double log_contrast = std::log(std::max(1.0, stiffness_contrast));
    return std::max(1.0e-6, taper * std::exp((rng.uniform() * 2.0 - 1.0) *
                                             0.5 * log_contrast));
  };

  // Main span-wise rod chain (distance 1).
  std::vector<double> edge_k(n > 1 ? n - 1 : 0);
  for (std::uint32_t i = 0; i + 1 < n; ++i) {
    const double k = edgeStiffness(i);
    edge_k[i] = k;
    addEntry(i, i, k);
    addEntry(i + 1, i + 1, k);
    addEntry(i, i + 1, -k);
    addEntry(i + 1, i, -k);
  }
  // Clamped root: strong grounding spring at node 0 (keeps the system SPD).
  if (n > 0) {
    const double root_k = (edge_k.empty() ? 1.0 : edge_k[0]) * 1.0e3;
    addEntry(0, 0, root_k);
  }

  // Longer-range beam couplings inside the half-width.  Each signed edge block
  // [[|v|, v], [v, |v|]] is PSD and the diagonal compensation preserves the
  // row diagonal-dominance envelope.
  for (std::uint32_t d = 2; d <= h; ++d) {
    for (std::uint32_t i = 0; i + d < n; ++i) {
      const double reference = edge_k.empty() ? 1.0 : edge_k[i % edge_k.size()];
      const double magnitude =
          reference * (0.02 + 0.10 * rng.uniform()) / static_cast<double>(d);
      const double sign = rng.uniform() < 0.5 ? -1.0 : 1.0;
      const double v = sign * magnitude;
      addEntry(i, i, std::abs(v));
      addEntry(i + d, i + d, std::abs(v));
      addEntry(i, i + d, v);
      addEntry(i + d, i, v);
    }
  }

  if (explicit_weights) {
    const double log_range = std::log(100.0);
    for (std::uint32_t i = 0; i < n; ++i) {
      m.weights[i] = std::exp((rng.uniform() * 2.0 - 1.0) * 0.5 * log_range);
    }
  }

  // b = A * x_true (double precision band matvec).
  for (std::uint32_t i = 0; i < n; ++i) {
    double value = 0.0;
    for (std::uint32_t k = 0; k < m.coefficient_stride; ++k) {
      const int j = static_cast<int>(i) - static_cast<int>(h) + static_cast<int>(k);
      if (j < 0 || j >= static_cast<int>(n)) continue;
      value += m.coefficients[static_cast<std::size_t>(i) * m.coefficient_stride + k] *
               built.truth[static_cast<std::size_t>(j)];
    }
    m.rhs[i] = value;
  }

  double baseline = 0.0;
  for (std::uint32_t i = 0; i < n; ++i) {
    const double w = explicit_weights ? m.weights[i] : 1.0;
    const double wr = w * m.rhs[i];
    baseline += wr * wr;
  }
  m.weighted_baseline = std::sqrt(baseline);
  return built;
}

BuiltModel makeZero(std::uint32_t n, std::uint8_t h, const std::string& id) {
  BuiltModel built;
  built.tag = "zero";
  built.expect = "unsolvable";
  built.has_truth = false;
  ModelInput& m = built.model;
  m.model_id = id;
  m.node_count = n;
  m.half_width = h;
  m.coefficient_stride = 2u * h + 1u;
  m.coefficients.assign(static_cast<std::size_t>(n) * m.coefficient_stride, 0.0);
  m.rhs.assign(n, 1.0);
  m.node_ids.resize(n);
  for (std::uint32_t i = 0; i < n; ++i) m.node_ids[i] = static_cast<int64_t>(i + 1);
  m.weighted_baseline = static_cast<double>(n);
  return built;
}

// Free-free chain Laplacian (no root grounding): exactly singular with a zero
// final Thomas pivot for equal stiffnesses.
BuiltModel makeFreeChain(std::uint32_t n, std::uint8_t h, const std::string& id) {
  BuiltModel built;
  built.tag = "free_chain_singular";
  built.expect = "unsolvable";
  built.has_truth = true;
  built.truth.assign(n, 1.0);  // exact null vector
  ModelInput& m = built.model;
  m.model_id = id;
  m.node_count = n;
  m.half_width = h;
  m.coefficient_stride = 2u * h + 1u;
  m.coefficients.assign(static_cast<std::size_t>(n) * m.coefficient_stride, 0.0);
  m.rhs.assign(n, 0.0);
  m.node_ids.resize(n);
  for (std::uint32_t i = 0; i < n; ++i) m.node_ids[i] = static_cast<int64_t>(i + 1);
  auto addEntry = [&](std::uint32_t i, std::uint32_t j, double v) {
    const int k = static_cast<int>(j) - static_cast<int>(i) + static_cast<int>(h);
    m.coefficients[static_cast<std::size_t>(i) * m.coefficient_stride +
                   static_cast<std::size_t>(k)] += v;
  };
  for (std::uint32_t i = 0; i + 1 < n; ++i) {
    addEntry(i, i, 1.0);
    addEntry(i + 1, i + 1, 1.0);
    addEntry(i, i + 1, -1.0);
    addEntry(i + 1, i, -1.0);
  }
  m.weighted_baseline = 1.0;
  return built;
}

// Severely near-singular band model: diagonal entries are ~1e-13 of the row
// off-diagonal norm and the chain has extreme stiffness contrast, pushing the
// effective condition beyond stable double recovery.  The residual contract
// rejects it; no displacement vector is accepted.
BuiltModel makeTinyDiagPathological(std::uint32_t n, std::uint8_t h,
                                   std::uint64_t seed, const std::string& id) {
  BuiltModel built = makeNormal(n, h, seed, id, 1.0e12, false, 1.0e-6, true);
  built.tag = "tiny_diag_near_singular";
  built.expect = "unsolvable";
  built.truth_tol = 1.0e-6;
  ModelInput& m = built.model;
  const std::uint32_t stride = m.coefficient_stride;
  Rng rng(seed ^ 0x517cc1b727220a95ULL);
  for (std::uint32_t i = 0; i < n; ++i) {
    double off_square = 0.0;
    double diagonal = 0.0;
    const std::size_t row_base = static_cast<std::size_t>(i) * stride;
    for (std::uint32_t k = 0; k < stride; ++k) {
      const double value = m.coefficients[row_base + k];
      if (static_cast<int>(k) == static_cast<int>(h)) diagonal = value;
      else off_square += value * value;
    }
    const double off_norm = std::sqrt(off_square);
    const double tiny_diag = (1.0e-13 + 1.0e-14 * rng.uniform()) * off_norm;
    const int diag_slot = static_cast<int>(h);
    m.coefficients[row_base + diag_slot] = (diagonal >= 0.0 ? 1.0 : -1.0) * tiny_diag;
  }
  // Rebuild RHS from the known truth so the system is consistent on paper.
  for (std::uint32_t i = 0; i < n; ++i) {
    double value = 0.0;
    for (std::uint32_t k = 0; k < stride; ++k) {
      const int j = static_cast<int>(i) - static_cast<int>(h) + static_cast<int>(k);
      if (j < 0 || j >= static_cast<int>(n)) continue;
      value += m.coefficients[static_cast<std::size_t>(i) * stride + k] *
               built.truth[static_cast<std::size_t>(j)];
    }
    m.rhs[i] = value;
  }
  double baseline = 0.0;
  for (double v : m.rhs) baseline += v * v;
  m.weighted_baseline = std::sqrt(baseline);
  return built;
}

struct ScenarioData {
  std::vector<BuiltModel> models;
  bool write_truth_file = false;
};

// Zero-diagonal symmetric path with odd n: the matrix has an exact zero
// eigenvalue (alternating null vector), while every diagonal is exactly zero
// and therefore far smaller than the row off-diagonal norm.  GEPP encounters
// an exact zero pivot inside the bandwidth and must classify it unsolvable.
BuiltModel makeZeroDiagSingular(std::uint32_t n, std::uint8_t h,
                                const std::string& id) {
  if ((n & 1U) == 0) n += 1;
  BuiltModel built;
  built.tag = "zero_diag_singular";
  built.expect = "unsolvable";
  built.has_truth = true;
  built.truth.resize(n);
  ModelInput& m = built.model;
  m.model_id = id;
  m.node_count = n;
  m.half_width = h;
  m.coefficient_stride = 2u * h + 1u;
  m.coefficients.assign(static_cast<std::size_t>(n) * m.coefficient_stride, 0.0);
  m.rhs.assign(n, 0.0);
  m.node_ids.resize(n);
  for (std::uint32_t i = 0; i < n; ++i) {
    m.node_ids[i] = static_cast<std::int64_t>(i + 1);
    built.truth[i] = std::sin(static_cast<double>((n + 1) / 2) *
                              3.14159265358979323846 * static_cast<double>(i + 1) /
                              static_cast<double>(n + 1));
  }
  auto addEntry = [&](std::uint32_t i, std::uint32_t j, double v) {
    const int k = static_cast<int>(j) - static_cast<int>(i) + static_cast<int>(h);
    m.coefficients[static_cast<std::size_t>(i) * m.coefficient_stride +
                   static_cast<std::size_t>(k)] += v;
  };
  for (std::uint32_t i = 0; i + 1 < n; ++i) {
    addEntry(i, i + 1, -1.0);
    addEntry(i + 1, i, -1.0);
  }
  for (std::uint32_t i = 0; i < n; ++i) {
    double value = 0.0;
    for (std::uint32_t k = 0; k < m.coefficient_stride; ++k) {
      const int j = static_cast<int>(i) - static_cast<int>(h) + static_cast<int>(k);
      if (j < 0 || j >= static_cast<int>(n)) continue;
      value += m.coefficients[static_cast<std::size_t>(i) * m.coefficient_stride + k] *
               built.truth[static_cast<std::size_t>(j)];
    }
    m.rhs[i] = value;
  }
  m.weighted_baseline = 1.0;
  return built;
}

ScenarioData buildScenario(const std::string& name, std::uint64_t seed) {
  ScenarioData data;
  auto& models = data.models;

  auto addNormal = [&](std::uint32_t n, std::uint8_t h, std::uint64_t s,
                       const std::string& id, double contrast = 1.0e3,
                       bool weights = false, double tol = 1.0e-9) {
    models.push_back(makeNormal(n, h, s, id, contrast, weights, tol));
  };

  if (name == "single") {
    data.write_truth_file = true;
    addNormal(1200, 4, seed ? seed : 11, "SINGLE-BLADE-0000", 1.0e3);
  } else if (name == "repeat") {
    data.write_truth_file = true;
    BuiltModel repeated = makeNormal(800, 4, 777, "REPEAT-BLADE-DUP", 1.0e3);
    for (int copy = 0; copy < 4; ++copy) {
      BuiltModel copy_model = repeated;
      copy_model.tag = "repeat_copy";
      models.push_back(std::move(copy_model));
    }
  } else if (name == "pathological") {
    data.write_truth_file = true;
    models.push_back(makeZero(400, 4, "PATH-ZERO-H4"));
    models.push_back(makeFreeChain(500, 2, "PATH-FREECHAIN-H2"));
    models.push_back(makeFreeChain(900, 7, "PATH-FREECHAIN-H7"));
    models.push_back(makeTinyDiagPathological(401, 4, 909, "PATH-TINYDIAG-H4"));
    models.push_back(makeZeroDiagSingular(601, 7, "PATH-ZERODIAG-H7"));
    addNormal(700, 5, 4242, "HIGH-CONTRAST-OK", 1.0e9, false, 1.0e-5);
    addNormal(450, 2, 4243, "MILD-WEIGHTED", 1.0e2, true, 1.0e-9);
  } else if (name == "smoke") {
    data.write_truth_file = true;
    for (std::uint32_t t = 0; t < 12; ++t) {
      const std::uint8_t h = static_cast<std::uint8_t>(2 + (t % 6));
      const std::uint32_t n = 400 + ((t * 137u) % 1100u);
      addNormal(n, h, 1000ULL + t, modelId("SMOKE-MIX", t), 1.0e3, (t % 4 == 0));
    }
    BuiltModel repeated = makeNormal(800, 4, 777, "REPEAT-BLADE-DUP", 1.0e3);
    models.push_back(repeated);
    addNormal(600, 4, 778, "REPEAT-FILLER-1");
    {
      BuiltModel copy = repeated;
      models.push_back(std::move(copy));
    }
    addNormal(650, 5, 779, "REPEAT-FILLER-2");
    {
      BuiltModel copy = repeated;
      models.push_back(std::move(copy));
    }
    models.push_back(makeZero(600, 4, "PATH-ZERO-H4"));
    models.push_back(makeFreeChain(500, 3, "PATH-FREECHAIN-H3"));
    models.push_back(makeTinyDiagPathological(401, 4, 909, "PATH-TINYDIAG-H4"));
    addNormal(700, 5, 4242, "HIGH-CONTRAST-OK", 1.0e9, false, 1.0e-5);
    addNormal(400, 2, 3001, "MIN-N400-H2");
    addNormal(1200, 7, 3002, "SMALL-WIDE-H7");
  } else if (name == "small4") {
    Rng rng(seed ? seed : 20261211ULL);
    for (std::uint32_t i = 0; i < 500; ++i) {
      const std::uint32_t n = rng.uniformInt(400, 2000);
      const double contrast = std::pow(10.0, rng.range(1.0, 4.0));
      addNormal(n, 4, (seed ? seed : 20261211ULL) + i * 7919ULL,
                modelId("B4-SMALL", i), contrast, false);
    }
  } else if (name == "large4") {
    Rng rng(seed ? seed : 40404ULL);
    for (std::uint32_t i = 0; i < 2000; ++i) {
      const std::uint32_t n = rng.uniformInt(4000, 9000);
      const double contrast = std::pow(10.0, rng.range(2.0, 4.0));
      addNormal(n, 4, (seed ? seed : 40404ULL) + i * 104729ULL,
                modelId("B4-LARGE", i), contrast, false);
    }
  } else if (name == "large7") {
    Rng rng(seed ? seed : 70707ULL);
    for (std::uint32_t i = 0; i < 2000; ++i) {
      const std::uint32_t n = rng.uniformInt(4000, 9000);
      const double contrast = std::pow(10.0, rng.range(2.0, 4.0));
      addNormal(n, 7, (seed ? seed : 70707ULL) + i * 1299709ULL,
                modelId("B7-LARGE", i), contrast, false);
    }
  } else if (name == "mixed") {
    Rng rng(seed ? seed : 5151ULL);
    for (std::uint32_t i = 0; i < 200; ++i) {
      const std::uint8_t h = static_cast<std::uint8_t>(2 + (i % 6));
      const std::uint32_t n = rng.uniformInt(400, 9000);
      addNormal(n, h, (seed ? seed : 5151ULL) + i * 15485863ULL,
                modelId("MIX", i), 1.0e3, (i % 5 == 0));
    }
  } else {
    std::fprintf(stderr, "unknown scenario: %s\n", name.c_str());
    std::exit(2);
  }
  return data;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr,
                 "usage: %s <smoke|single|repeat|pathological|small4|large4|"
                 "large7|mixed> <output.blb> [seed]\n",
                 argv[0]);
    return 2;
  }
  const std::string scenario = argv[1];
  const std::string output = argv[2];
  const std::uint64_t seed = argc >= 4 ? std::strtoull(argv[3], nullptr, 10) : 0;

  ScenarioData data = buildScenario(scenario, seed);
  if (data.models.empty()) {
    std::fprintf(stderr, "scenario produced no models\n");
    return 2;
  }

  BatchWriter writer(output);
  if (!writer.good()) {
    std::fprintf(stderr, "%s\n", writer.error().c_str());
    return 1;
  }
  if (!writer.writeHeader(static_cast<std::uint32_t>(data.models.size()))) {
    std::fprintf(stderr, "%s\n", writer.error().c_str());
    return 1;
  }
  for (const BuiltModel& built : data.models) {
    if (!writer.writeModel(built.model)) {
      std::fprintf(stderr, "%s\n", writer.error().c_str());
      return 1;
    }
  }

  const std::string expected_path = output + ".expected.json";
  std::ofstream expected(expected_path, std::ios::binary | std::ios::trunc);
  if (!expected) {
    std::fprintf(stderr, "cannot write %s\n", expected_path.c_str());
    return 1;
  }

  std::string truth_path;
  std::ofstream truth;
  std::uint64_t truth_bytes = 0;
  if (data.write_truth_file) {
    truth_path = output + ".truth.bin";
    truth.open(truth_path, std::ios::binary | std::ios::trunc);
    if (!truth) {
      std::fprintf(stderr, "cannot write %s\n", truth_path.c_str());
      return 1;
    }
  }

  expected << "{\n";
  expected << "  \"format\": \"blade-expected/1\",\n";
  expected << "  \"scenario\": \"" << scenario << "\",\n";
  expected << "  \"seed\": " << seed << ",\n";
  expected << "  \"truth_file\": ";
  if (data.write_truth_file) expected << "\"" << truth_path << "\"";
  else expected << "null";
  expected << ",\n  \"models\": [\n";

  for (std::size_t i = 0; i < data.models.size(); ++i) {
    const BuiltModel& built = data.models[i];
    std::uint64_t offset_bytes = 0;
    if (data.write_truth_file && built.has_truth) {
      offset_bytes = truth_bytes;
      truth.write(reinterpret_cast<const char*>(built.truth.data()),
                  static_cast<std::streamsize>(built.truth.size() * sizeof(double)));
      truth_bytes += built.truth.size() * sizeof(double);
    }
    expected << "    {\"index\": " << i << ", \"model_id\": \""
             << built.model.model_id << "\", \"tag\": \"" << built.tag
             << "\", \"expect\": \"" << built.expect << "\", \"n\": "
             << built.model.node_count << ", \"h\": "
             << static_cast<unsigned>(built.model.half_width)
             << ", \"truth_offset_bytes\": " << offset_bytes
             << ", \"truth_count\": " << built.truth.size()
             << ", \"truth_tol\": " << std::setprecision(3) << built.truth_tol
             << "}" << (i + 1 == data.models.size() ? "\n" : ",\n");
  }
  expected << "  ]\n}\n";
  if (truth.is_open()) truth.close();

  std::printf("MAKE_BATCH scenario=%s output=%s models=%zu expected=%s",
              scenario.c_str(), output.c_str(), data.models.size(),
              expected_path.c_str());
  if (data.write_truth_file) std::printf(" truth=%s", truth_path.c_str());
  std::printf("\n");
  return 0;
}
