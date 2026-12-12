#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <chrono>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace knn {

constexpr int DIM_FULL = 256;
constexpr int DIM_PROJ = 32;
constexpr int TOP_K = 20;
constexpr int PROJ_SCALE = 8;

using i8 = int8_t;
using u8 = uint8_t;
using i16 = int16_t;
using u16 = uint16_t;
using i32 = int32_t;
using u32 = uint32_t;
using i64 = int64_t;
using u64 = uint64_t;

struct Timer {
  using clock = std::chrono::steady_clock;
  clock::time_point start = clock::now();
  void reset() { start = clock::now(); }
  double elapsed_sec() const {
    return std::chrono::duration<double>(clock::now() - start).count();
  }
};

struct Rng {
  u64 state;
  explicit Rng(u64 seed) : state(seed ? seed : 0x9e3779b97f4a7c15ULL) {}
  u64 next_u64() {
    u64 z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }
  u32 next_u32() { return static_cast<u32>(next_u64() >> 32); }
  int uniform_int(int lo, int hi) {
    if (hi <= lo) return lo;
    return lo + static_cast<int>(next_u32() % static_cast<u32>(hi - lo + 1));
  }
  double uniform01() {
    return (next_u64() >> 11) * 0x1.0p-53;
  }
  double gaussian() {
    double u1 = std::max(uniform01(), 1e-12);
    double u2 = uniform01();
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * 3.14159265358979323846 * u2);
  }
};

void write_u32(std::ofstream& os, u32 v);
void write_i32(std::ofstream& os, i32 v);
void write_i64(std::ofstream& os, i64 v);
void write_bytes(std::ofstream& os, const void* p, size_t n);
void write_magic(std::ofstream& os, const char tag[4]);

u32 read_u32(std::ifstream& is);
i32 read_i32(std::ifstream& is);
i64 read_i64(std::ifstream& is);
void read_bytes(std::ifstream& is, void* p, size_t n);
void read_magic(std::ifstream& is, const char expected[4]);
void open_out(std::ofstream& os, const std::string& path);
void open_in(std::ifstream& is, const std::string& path);

std::string join_path(const std::string& dir, const std::string& name);
void write_manifest(const std::string& path,
                    const std::vector<std::pair<std::string, std::string>>& kv);
std::vector<std::pair<std::string, std::string>> read_manifest(const std::string& path);
std::string get_manifest_value(
    const std::vector<std::pair<std::string, std::string>>& kv,
    const std::string& key);

long peak_rss_bytes();
long current_rss_bytes();
unsigned hardware_threads();

}  // namespace knn
