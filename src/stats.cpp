#include "seedlab/stats.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <sstream>

namespace seedlab {

double clamp01(double value) {
  if (!std::isfinite(value)) return 0.0;
  return std::max(0.0, std::min(1.0, value));
}

double quantile_normal(double p) {
  p = std::max(1e-12, std::min(1.0 - 1e-12, p));
  if (p < 0.5) return -quantile_normal(1.0 - p);
  const double target = 2.0 * p - 1.0;
  double low = 0.0;
  double high = 8.0;
  for (int iteration = 0; iteration < 70; ++iteration) {
    const double middle = (low + high) * 0.5;
    if (std::erf(middle / std::sqrt(2.0)) < target) {
      low = middle;
    } else {
      high = middle;
    }
  }
  return (low + high) * 0.5;
}

namespace {

void wilson_double(double successes, double trials, double z,
                   double& lower, double& upper) {
  if (trials <= 0.0) {
    lower = 0.0;
    upper = 1.0;
    return;
  }
  const double p = clamp01(successes / trials);
  const double z2 = z * z;
  const double denominator = 1.0 + z2 / trials;
  const double center = (p + z2 / (2.0 * trials)) / denominator;
  const double variance =
      p * (1.0 - p) / trials + z2 / (4.0 * trials * trials);
  const double half = z * std::sqrt(std::max(0.0, variance)) / denominator;
  lower = clamp01(center - half);
  upper = clamp01(center + half);
  if (upper <= lower) {
    const double epsilon = 1e-12;
    lower = clamp01(lower - epsilon);
    upper = clamp01(upper + epsilon);
  }
}

}  // namespace

void wilson_interval(long long successes, long long trials, double z,
                     double& lower, double& upper) {
  wilson_double(static_cast<double>(std::max(0LL, successes)),
                static_cast<double>(std::max(0LL, trials)), z, lower, upper);
}

double median_long_long(std::vector<long long> values) {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  const std::size_t middle = values.size() / 2;
  if (values.size() % 2 == 1) return static_cast<double>(values[middle]);
  return (static_cast<double>(values[middle - 1]) +
          static_cast<double>(values[middle])) * 0.5;
}

long long parse_integer_lenient(const std::string& text, bool* ok) {
  std::string cleaned;
  for (char ch : text) {
    if (std::isdigit(static_cast<unsigned char>(ch)) || ch == '-' || ch == '+') {
      cleaned.push_back(ch);
    } else if (!cleaned.empty() && (ch == '.' || ch == ',')) {
      break;
    } else if (!cleaned.empty() && !std::isdigit(static_cast<unsigned char>(cleaned.back()))) {
      break;
    }
  }
  try {
    std::size_t used = 0;
    long long value = std::stoll(cleaned, &used);
    if (ok != nullptr) *ok = used > 0;
    return value;
  } catch (...) {
    if (ok != nullptr) *ok = false;
    return 0;
  }
}

double parse_double_lenient(const std::string& text, bool* ok) {
  std::string cleaned;
  bool seen_digit = false;
  for (char ch : text) {
    if (std::isdigit(static_cast<unsigned char>(ch)) || ch == '.' || ch == '-' ||
        ch == '+' || ch == 'e' || ch == 'E') {
      cleaned.push_back(ch);
      if (std::isdigit(static_cast<unsigned char>(ch))) seen_digit = true;
    } else if (seen_digit) {
      break;
    }
  }
  try {
    std::size_t used = 0;
    double value = std::stod(cleaned, &used);
    if (ok != nullptr) *ok = used > 0 && std::isfinite(value);
    return value;
  } catch (...) {
    if (ok != nullptr) *ok = false;
    return 0.0;
  }
}

int parse_date_ordinal(const std::string& text) {
  std::vector<int> numbers;
  std::string current;
  for (char ch : text) {
    if (std::isdigit(static_cast<unsigned char>(ch))) {
      current.push_back(ch);
    } else if (!current.empty()) {
      numbers.push_back(std::stoi(current));
      current.clear();
    }
  }
  if (!current.empty()) numbers.push_back(std::stoi(current));
  if (numbers.size() < 3) {
    if (numbers.size() == 1 && numbers[0] >= 19000101 && numbers[0] <= 21001231) {
      const int compact = numbers[0];
      numbers = {compact / 10000, (compact / 100) % 100, compact % 100};
    } else {
      return -1;
    }
  }
  int year = numbers[0];
  int month = numbers[1];
  int day = numbers[2];
  if (year < 100) year += 2000;
  if (month < 1 || month > 12 || day < 1 || day > 31) return -1;
  const long long shifted_year = year - (month <= 2 ? 1 : 0);
  const long long era = (shifted_year >= 0 ? shifted_year : shifted_year - 399) / 400;
  const long long year_of_era = shifted_year - era * 400;
  const long long adjusted_month = month + (month > 2 ? -3 : 9);
  const long long day_of_year = (153 * adjusted_month + 2) / 5 + day - 1;
  const long long day_of_era =
      year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  const long long days = era * 146097 + day_of_era - 719468;
  return static_cast<int>(days);
}

void batch_interval(const std::vector<Observation>& rows, double point,
                    double confidence, double& lower, double& upper) {
  long long total_k = 0;
  long long total_n = 0;
  for (const Observation& row : rows) {
    if (row.germinated >= 0 && row.sample_size > 0) {
      total_k += std::max(0LL, row.germinated);
      total_n += row.sample_size;
    }
  }
  if (total_n <= 0) {
    lower = 0.0;
    upper = 1.0;
    return;
  }

  const double pooled = static_cast<double>(total_k) / static_cast<double>(total_n);
  double pearson = 0.0;
  int compared = 0;
  if (pooled > 1e-12 && pooled < 1.0 - 1e-12) {
    for (const Observation& row : rows) {
      if (row.germinated < 0 || row.sample_size <= 0) continue;
      const double expected = pooled * static_cast<double>(row.sample_size);
      const double variance =
          row.sample_size * pooled * (1.0 - pooled);
      if (variance > 1e-12) {
        const double residual =
            static_cast<double>(std::max(0LL, row.germinated)) - expected;
        pearson += residual * residual / variance;
        ++compared;
      }
    }
  }
  const double dispersion =
      std::max(1.0, pearson / static_cast<double>(std::max(1, compared - 1)));
  const double effective_trials =
      static_cast<double>(total_n) / std::sqrt(dispersion);
  const double effective_successes = clamp01(point) * effective_trials;
  const double bounded_confidence = std::max(0.5, std::min(0.999, confidence));
  double z = quantile_normal((1.0 + bounded_confidence) * 0.5);
  z = std::max(1.96, z);

  wilson_double(effective_successes, effective_trials, z, lower, upper);

  // A small model-margin prevents one strongly structured boundary series
  // from being judged by an unrealistically exact sampling model.
  const double margin = 0.010 + 0.020 / std::sqrt(static_cast<double>(rows.size()));
  lower = clamp01(lower - margin);
  upper = clamp01(upper + margin);
  if (upper - lower < 1e-6) {
    const double center = clamp01((lower + upper) * 0.5);
    lower = clamp01(center - 1e-4);
    upper = clamp01(center + 1e-4);
  }
}

}  // namespace seedlab
