// Minimal dependency-free unit tests for the blade banded solver core and the
// binary container round trip.  Build/run via CTest or scripts/build.sh.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "batch_format.h"
#include "blade_solver.h"

using namespace blade;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    std::fprintf(stderr, "TEST_FAIL: %s\n", message.c_str());
    ++g_failures;
  }
}

// Build a grounded SPD banded chain with the same centered storage contract.
ModelInput makeSpdModel(std::uint32_t n, std::uint8_t h, std::uint64_t seed,
                        bool weights = false) {
  ModelInput m;
  m.model_id = "unit";
  m.node_count = n;
  m.half_width = h;
  m.weight_kind = weights ? 1 : 0;
  m.coefficient_stride = 2u * h + 1u;
  m.coefficients.assign(static_cast<std::size_t>(n) * m.coefficient_stride, 0.0);
  m.rhs.resize(n);
  m.node_ids.resize(n);
  if (weights) m.weights.resize(n);

  std::uint64_t state = seed ? seed : 12345ULL;
  auto rnd = [&]() {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<double>((state >> 33) & 0xffffff) / 16777216.0;
  };

  std::vector<double> x_true(n);
  for (std::uint32_t i = 0; i < n; ++i) {
    m.node_ids[i] = static_cast<std::int64_t>(i + 1);
    x_true[i] = std::sin(0.03 * i + seed) + 0.1 * (rnd() - 0.5);
    if (weights) m.weights[i] = 0.5 + rnd();
  }

  auto add = [&](std::uint32_t i, std::uint32_t j, double v) {
    const int k = static_cast<int>(j) - static_cast<int>(i) + h;
    m.coefficients[static_cast<std::size_t>(i) * m.coefficient_stride + k] += v;
  };

  std::vector<double> edge_k(n > 1 ? n - 1 : 0);
  for (std::uint32_t i = 0; i + 1 < n; ++i) {
    const double k = 0.5 + rnd();
    edge_k[i] = k;
    add(i, i, k);
    add(i + 1, i + 1, k);
    add(i, i + 1, -k);
    add(i + 1, i, -k);
  }
  if (n > 0) add(0, 0, (edge_k.empty() ? 1.0 : edge_k[0]) * 1e3);
  for (std::uint32_t d = 2; d <= h; ++d) {
    for (std::uint32_t i = 0; i + d < n; ++i) {
      const double v = (0.05 / d) * (rnd() * 2.0 - 1.0);
      add(i, i, std::abs(v));
      add(i + d, i + d, std::abs(v));
      add(i, i + d, v);
      add(i + d, i, v);
    }
  }

  for (std::uint32_t i = 0; i < n; ++i) {
    double value = 0.0;
    for (std::uint32_t k = 0; k < m.coefficient_stride; ++k) {
      const int j = static_cast<int>(i) - h + static_cast<int>(k);
      if (j < 0 || j >= static_cast<int>(n)) continue;
      value += m.coefficients[static_cast<std::size_t>(i) * m.coefficient_stride + k] *
               x_true[static_cast<std::size_t>(j)];
    }
    m.rhs[i] = value;
  }
  double baseline = 0.0;
  for (std::uint32_t i = 0; i < n; ++i) {
    const double w = weights ? m.weights[i] : 1.0;
    const double wr = w * m.rhs[i];
    baseline += wr * wr;
  }
  m.weighted_baseline = std::sqrt(baseline);
  return m;
}

void testKnownSolution() {
  for (std::uint8_t h : {2, 3, 4, 7}) {
    const std::uint32_t n = h == 7 ? 640 : 220;
    ModelInput model = makeSpdModel(n, h, 700u + h, h == 4);
    SolveResult result = solveModel(model);
    check(result.status == SolveStatus::Solved,
          "known-solution h=" + std::to_string(h) + " status=" + result.reason);
    check(result.relative_residual <= 1e-12,
          "known-solution h=" + std::to_string(h) + " residual " +
              std::to_string(result.relative_residual));
    check(result.solution.size() == n, "solution length matches n");
  }

  // Explicit accuracy check with a simple deterministic tridiagonal system.
  const std::uint32_t n = 300;
  ModelInput m;
  m.model_id = "tridiag";
  m.node_count = n;
  m.half_width = 2;
  m.coefficient_stride = 5;
  m.coefficients.assign(static_cast<std::size_t>(n) * 5, 0.0);
  m.rhs.resize(n);
  m.node_ids.resize(n);
  std::vector<double> x_true(n);
  for (std::uint32_t i = 0; i < n; ++i) {
    m.node_ids[i] = static_cast<std::int64_t>(i + 1);
    x_true[i] = std::cos(0.02 * i) + 0.3;
  }
  auto slot = [](int i, int j, int h) { return j - i + h; };
  for (std::uint32_t i = 0; i < n; ++i) {
    m.coefficients[static_cast<std::size_t>(i) * 5 + slot(i, i, 2)] = 4.0;
    if (i + 1 < n) {
      m.coefficients[static_cast<std::size_t>(i) * 5 + slot(i, i + 1, 2)] = -1.0;
      m.coefficients[static_cast<std::size_t>(i + 1) * 5 + slot(i + 1, i, 2)] = -1.0;
    }
    double value = 0.0;
    for (int k = 0; k < 5; ++k) {
      const int j = static_cast<int>(i) - 2 + k;
      if (j < 0 || j >= static_cast<int>(n)) continue;
      value += m.coefficients[static_cast<std::size_t>(i) * 5 + k] * x_true[j];
    }
    m.rhs[i] = value;
  }
  m.weighted_baseline = 1.0;
  SolveResult result = solveModel(m);
  check(result.status == SolveStatus::Solved, "tridiag solve status");
  check(result.relative_residual <= 1e-12, "tridiag residual");
  double err = 0.0;
  for (std::uint32_t i = 0; i < n; ++i) {
    err = std::max(err, std::abs(result.solution[i] - x_true[i]));
  }
  check(err <= 1e-10, "tridiag solution accuracy err=" + std::to_string(err));
}

void testSingularAndPathological() {
  ModelInput zero;
  zero.model_id = "zero";
  zero.node_count = 400;
  zero.half_width = 4;
  zero.coefficient_stride = 9;
  zero.coefficients.assign(400 * 9, 0.0);
  zero.rhs.assign(400, 1.0);
  zero.node_ids.resize(400);
  zero.weighted_baseline = 400.0;
  SolveResult z = solveModel(zero);
  check(z.status == SolveStatus::Singular, "zero matrix must be SINGULAR");
  check(z.solution.empty(), "singular model must not carry a solution vector");

  // Free-free chain Laplacian: exactly singular.
  const std::uint32_t n = 500;
  ModelInput free;
  free.model_id = "free-chain";
  free.node_count = n;
  free.half_width = 3;
  free.coefficient_stride = 7;
  free.coefficients.assign(static_cast<std::size_t>(n) * 7, 0.0);
  free.rhs.assign(n, 0.0);
  free.node_ids.resize(n);
  auto add = [&](std::uint32_t i, std::uint32_t j, double v) {
    const int k = static_cast<int>(j) - static_cast<int>(i) + 3;
    free.coefficients[static_cast<std::size_t>(i) * 7 + k] += v;
  };
  for (std::uint32_t i = 0; i + 1 < n; ++i) {
    add(i, i, 1.0);
    add(i + 1, i + 1, 1.0);
    add(i, i + 1, -1.0);
    add(i + 1, i, -1.0);
  }
  free.weighted_baseline = 1.0;
  SolveResult f = solveModel(free);
  check(!isSolvable(f.status), "free-free chain must be unsolvable");
  check(f.solution.empty(), "free chain must not emit a vector");
}

void testRepeatAndThreadDeterminism() {
  ModelInput model = makeSpdModel(900, 4, 999);
  SolveResult a = solveModel(model);
  SolveResult b = solveModel(model);
  check(a.status == SolveStatus::Solved && b.status == SolveStatus::Solved,
        "repeat base solves");
  check(a.solution == b.solution, "repeated calls produce bit-identical vectors");
  check(a.relative_residual == b.relative_residual, "repeated residuals identical");

  std::vector<SolveResult> results(8);
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&, t]() { results[t] = solveModel(model); });
  }
  for (auto& thread : threads) thread.join();
  for (int t = 1; t < 8; ++t) {
    check(results[t].solution == results[0].solution,
          "thread " + std::to_string(t) + " solution differs");
    check(results[t].relative_residual == results[0].relative_residual,
          "thread " + std::to_string(t) + " residual differs");
    check(results[t].status == results[0].status, "thread status differs");
  }
}

void testContainerRoundTrip() {
  const std::string path = "/tmp/blade_unit_roundtrip.blb";
  ModelInput model = makeSpdModel(512, 5, 31337, true);
  model.model_id = "round-trip-\xe5\x8f\xb6";  // UTF-8 id
  {
    BatchWriter writer(path);
    check(writer.good(), "writer opens");
    check(writer.writeHeader(1), "write header");
    check(writer.writeModel(model), "write model");
  }
  BatchReader reader(path);
  check(reader.good(), "reader opens");
  check(reader.readHeader(), "read header");
  check(reader.header().model_count == 1, "header count");
  ModelInput loaded;
  check(reader.readModel(loaded), "read model");
  check(loaded.model_id == model.model_id, "utf8 model id round trip");
  check(loaded.node_count == model.node_count, "n round trip");
  check(loaded.half_width == model.half_width, "h round trip");
  check(loaded.coefficients == model.coefficients, "coefficients round trip");
  check(loaded.rhs == model.rhs, "rhs round trip");
  check(loaded.weights == model.weights, "weights round trip");
  check(loaded.node_ids == model.node_ids, "node ids round trip");

  SolveResult result = solveModel(loaded);
  check(result.status == SolveStatus::Solved, "round-tripped model solves");
  check(result.relative_residual <= 1e-12, "round-tripped residual");

  const std::string sol_path = "/tmp/blade_unit_solutions.bls";
  {
    SolutionWriter writer(sol_path, 1);
    check(writer.good(), "solution writer opens");
    const std::uint64_t offset = writer.writeRecord(0, loaded, result);
    check(offset != 0, "solution record offset");
    check(writer.close(), "solution close");
  }
}

void testInvalidInputs() {
  ModelInput bad;
  bad.node_count = 10;
  bad.half_width = 9;
  bad.coefficient_stride = 19;
  SolveResult r = solveModel(bad);
  check(r.status == SolveStatus::InvalidModel, "half-width 9 rejected");

  ModelInput short_arrays = makeSpdModel(100, 4, 1);
  short_arrays.coefficients.pop_back();
  SolveResult r2 = solveModel(short_arrays);
  check(r2.status == SolveStatus::InvalidModel, "inconsistent arrays rejected");
}

}  // namespace

int main() {
  testKnownSolution();
  testSingularAndPathological();
  testRepeatAndThreadDeterminism();
  testContainerRoundTrip();
  testInvalidInputs();
  if (g_failures != 0) {
    std::fprintf(stderr, "UNIT_TESTS_FAILED failures=%d\n", g_failures);
    return 1;
  }
  std::printf("UNIT_TESTS_OK all checks passed\n");
  return 0;
}
