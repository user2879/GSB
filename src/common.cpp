#include "common.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>
#include <thread>
#include <unistd.h>
#include <sys/resource.h>

namespace knn {

void open_out(std::ofstream& os, const std::string& path) {
  os.exceptions(std::ios::failbit | std::ios::badbit);
  os.open(path, std::ios::binary | std::ios::trunc);
}

void open_in(std::ifstream& is, const std::string& path) {
  is.exceptions(std::ios::failbit | std::ios::badbit);
  is.open(path, std::ios::binary);
}

void write_u32(std::ofstream& os, u32 v) { os.write(reinterpret_cast<const char*>(&v), 4); }
void write_i32(std::ofstream& os, i32 v) { os.write(reinterpret_cast<const char*>(&v), 4); }
void write_i64(std::ofstream& os, i64 v) { os.write(reinterpret_cast<const char*>(&v), 8); }
void write_bytes(std::ofstream& os, const void* p, size_t n) {
  os.write(reinterpret_cast<const char*>(p), static_cast<std::streamsize>(n));
}
void write_magic(std::ofstream& os, const char tag[4]) { os.write(tag, 4); }

u32 read_u32(std::ifstream& is) {
  u32 v = 0;
  is.read(reinterpret_cast<char*>(&v), 4);
  return v;
}
i32 read_i32(std::ifstream& is) {
  i32 v = 0;
  is.read(reinterpret_cast<char*>(&v), 4);
  return v;
}
i64 read_i64(std::ifstream& is) {
  i64 v = 0;
  is.read(reinterpret_cast<char*>(&v), 8);
  return v;
}
void read_bytes(std::ifstream& is, void* p, size_t n) {
  is.read(reinterpret_cast<char*>(p), static_cast<std::streamsize>(n));
}
void read_magic(std::ifstream& is, const char expected[4]) {
  char tag[4];
  is.read(tag, 4);
  if (std::memcmp(tag, expected, 4) != 0) {
    throw std::runtime_error(std::string("bad magic: expected ") + expected);
  }
}

std::string join_path(const std::string& dir, const std::string& name) {
  if (dir.empty() || dir.back() == '/') return dir + name;
  return dir + "/" + name;
}

void write_manifest(const std::string& path,
                    const std::vector<std::pair<std::string, std::string>>& kv) {
  std::ofstream os;
  open_out(os, path);
  for (const auto& [k, v] : kv) os << k << "=" << v << "\n";
}

std::vector<std::pair<std::string, std::string>> read_manifest(const std::string& path) {
  std::ifstream is;
  is.open(path);
  if (!is) throw std::runtime_error("cannot open manifest " + path);
  std::vector<std::pair<std::string, std::string>> kv;
  std::string line;
  while (std::getline(is, line)) {
    if (line.empty() || line[0] == '#') continue;
    auto pos = line.find('=');
    if (pos == std::string::npos) continue;
    kv.emplace_back(line.substr(0, pos), line.substr(pos + 1));
  }
  return kv;
}

std::string get_manifest_value(
    const std::vector<std::pair<std::string, std::string>>& kv,
    const std::string& key) {
  for (const auto& [k, v] : kv) {
    if (k == key) return v;
  }
  throw std::runtime_error("manifest key missing: " + key);
}

long peak_rss_bytes() {
  struct rusage ru {};
  getrusage(RUSAGE_SELF, &ru);
  return static_cast<long>(ru.ru_maxrss) * 1024L;
}

long current_rss_bytes() {
  long page_kb = sysconf(_SC_PAGESIZE) / 1024L;
  std::ifstream is("/proc/self/statm");
  long size_pages = 0, resident_pages = 0;
  if (is) is >> size_pages >> resident_pages;
  return resident_pages * page_kb * 1024L;
}

unsigned hardware_threads() {
  unsigned n = std::thread::hardware_concurrency();
  return n ? n : 4u;
}

}  // namespace knn
