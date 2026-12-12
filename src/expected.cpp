#include "expected.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace ws {

static std::vector<std::string> split_csv(const std::string& line) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : line) {
    if (c == ',') {
      out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  out.push_back(cur);
  return out;
}

static double parse_double_or_na(const std::string& s, bool& is_na) {
  if (s == "NA" || s.empty()) {
    is_na = true;
    return 0.0;
  }
  is_na = false;
  return std::strtod(s.c_str(), nullptr);
}

std::vector<ExpectedGroup> load_expected(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open expected list: " + path);
  std::vector<ExpectedGroup> out;
  std::string line;
  bool first = true;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    if (first) {  // 跳过表头
      first = false;
      if (line.find("indicator") != std::string::npos) continue;
    }
    auto f = split_csv(line);
    if (f.size() != 9)
      throw std::runtime_error("bad expected-list line: " + line);
    ExpectedGroup g;
    g.indicator = static_cast<uint32_t>(std::stoul(f[0]));
    g.point = static_cast<uint32_t>(std::stoul(f[1]));
    g.valid_count = std::stoull(f[2]);
    g.null_count = std::stoull(f[3]);
    g.trunc_count = std::stoull(f[4]);
    bool na_sum, na_mean, na_min, na_max;
    g.sum = parse_double_or_na(f[5], na_sum);
    g.mean = parse_double_or_na(f[6], na_mean);
    g.min = parse_double_or_na(f[7], na_min);
    g.max = parse_double_or_na(f[8], na_max);
    g.has_value = !(na_mean && na_min && na_max);
    if (g.has_value && (na_mean || na_min || na_max))
      throw std::runtime_error("inconsistent NA fields in line: " + line);
    out.push_back(g);
  }
  return out;
}

static void write_double_or_na(std::ostream& os, bool has, double v) {
  if (!has) {
    os << "NA";
    return;
  }
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.17g", v);
  os << buf;
}

void write_summary_csv(const Summary& s, std::ostream& os) {
  os << "indicator,point,valid_count,null_count,trunc_count,sum,mean,min,max\n";
  for (const auto& kv : s.groups) {
    uint32_t indicator = static_cast<uint32_t>(kv.first >> 32);
    uint32_t point = static_cast<uint32_t>(kv.first & 0xFFFFFFFFu);
    const GroupStats& g = kv.second;
    os << indicator << ',' << point << ',' << g.valid_count << ','
       << g.null_count << ',' << g.trunc_count << ',';
    write_double_or_na(os, g.has_value, g.sum);
    os << ',';
    write_double_or_na(os, g.has_value, g.mean());
    os << ',';
    write_double_or_na(os, g.has_value, g.min);
    os << ',';
    write_double_or_na(os, g.has_value, g.max);
    os << '\n';
  }
}

static bool close_enough(double a, double b) {
  double diff = std::fabs(a - b);
  if (diff <= 1e-12) return true;
  double scale = std::max(std::fabs(a), std::fabs(b));
  return diff <= 1e-9 * scale;
}

uint64_t compare_summary(const Summary& s,
                         const std::vector<ExpectedGroup>& expected,
                         std::ostream& os, size_t max_print) {
  std::unordered_map<uint64_t, const ExpectedGroup*> exp_map;
  for (const auto& e : expected)
    exp_map[make_group_key(e.indicator, e.point)] = &e;

  uint64_t mismatches = 0;
  size_t printed = 0;
  auto report = [&](const std::string& msg) {
    ++mismatches;
    if (printed < max_print) {
      os << "MISMATCH: " << msg << '\n';
      ++printed;
    }
  };

  for (const auto& kv : s.groups) {
    uint32_t indicator = static_cast<uint32_t>(kv.first >> 32);
    uint32_t point = static_cast<uint32_t>(kv.first & 0xFFFFFFFFu);
    const GroupStats& g = kv.second;
    auto it = exp_map.find(kv.first);
    if (it == exp_map.end()) {
      report("group (" + std::to_string(indicator) + "," +
             std::to_string(point) + ") in summary but not in expected list");
      continue;
    }
    const ExpectedGroup& e = *it->second;
    std::ostringstream why;
    bool bad = false;
    if (g.valid_count != e.valid_count) {
      why << " valid_count " << g.valid_count << " != " << e.valid_count;
      bad = true;
    }
    if (g.null_count != e.null_count) {
      why << " null_count " << g.null_count << " != " << e.null_count;
      bad = true;
    }
    if (g.trunc_count != e.trunc_count) {
      why << " trunc_count " << g.trunc_count << " != " << e.trunc_count;
      bad = true;
    }
    if (g.has_value != e.has_value) {
      why << " has_value " << g.has_value << " != " << e.has_value;
      bad = true;
    } else if (g.has_value) {
      if (!close_enough(g.sum, e.sum)) {
        why << " sum " << g.sum << " != " << e.sum;
        bad = true;
      }
      if (!close_enough(g.mean(), e.mean)) {
        why << " mean " << g.mean() << " != " << e.mean;
        bad = true;
      }
      if (!close_enough(g.min, e.min)) {
        why << " min " << g.min << " != " << e.min;
        bad = true;
      }
      if (!close_enough(g.max, e.max)) {
        why << " max " << g.max << " != " << e.max;
        bad = true;
      }
    }
    if (bad)
      report("group (" + std::to_string(indicator) + "," +
             std::to_string(point) + "):" + why.str());
    exp_map.erase(it);
  }
  for (const auto& kv : exp_map) {
    report("group (" + std::to_string(kv.second->indicator) + "," +
           std::to_string(kv.second->point) +
           ") in expected list but missing from summary");
  }
  return mismatches;
}

}  // namespace ws
