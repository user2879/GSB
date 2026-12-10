#pragma once

#include "seedlab/types.hpp"

#include <string>
#include <vector>

namespace seedlab {

double clamp01(double value);
double quantile_normal(double p);
void wilson_interval(long long successes, long long trials, double z,
                     double& lower, double& upper);
double median_long_long(std::vector<long long> values);
int parse_date_ordinal(const std::string& text);
long long parse_integer_lenient(const std::string& text, bool* ok = nullptr);
double parse_double_lenient(const std::string& text, bool* ok = nullptr);

// Conservative final interval for a batch.  The over-dispersion factor keeps
// structural edge cases (late bursts, scale regimes and interrupted series)
// from producing artificially narrow binomial intervals.
void batch_interval(const std::vector<Observation>& rows, double point,
                    double confidence, double& lower, double& upper);

}  // namespace seedlab
