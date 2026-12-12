#include "soil_carbon.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <sstream>

namespace soil {

namespace {

std::uint64_t splitmix64(std::uint64_t& state) {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

double deterministic_unit(std::uint64_t& state) {
    const std::uint64_t value = splitmix64(state);
    return static_cast<double>(value >> 11) * (1.0 / 9007199254740992.0);
}

double inverse_normal_cdf(double p) {
    // Peter J. Acklam's rational approximation, accurate to about 1e-9.
    if (p <= 0.0) return -std::numeric_limits<double>::infinity();
    if (p >= 1.0) return std::numeric_limits<double>::infinity();
    static const double a[] = {
        -3.969683028665376e+01, 2.209460984245205e+02, -2.759285104469687e+02,
        1.383577518672690e+02, -3.066479806614716e+01, 2.506628277459239e+00};
    static const double b[] = {
        -5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02,
        6.680131188771972e+01, -1.328068155288572e+01};
    static const double c[] = {
        -7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00,
        -2.549732539343734e+00, 4.374664141464968e+00, 2.938163982698783e+00};
    static const double d[] = {
        7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00,
        3.754408661907416e+00};
    const double low = 0.02425;
    const double high = 1.0 - low;
    if (p < low) {
        const double q = std::sqrt(-2.0 * std::log(p));
        return (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
               ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    }
    if (p > high) {
        const double q = std::sqrt(-2.0 * std::log(1.0 - p));
        return -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
               ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    }
    const double q = p - 0.5;
    const double r = q * q;
    return (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
           (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
}

double unit_value_at_rank(const std::vector<std::pair<double, double>>& weighted,
                          double total_weight,
                          double mean_weight,
                          double rank_one_based) {
    if (weighted.empty()) return kNaN;
    if (rank_one_based <= 1.0) return weighted.front().first;
    if (rank_one_based >= static_cast<double>(weighted.size())) return weighted.back().first;
    const double target = rank_one_based * mean_weight;
    double cumulative = 0.0;
    const double tolerance = 1e-12 * std::max(1.0, total_weight);
    for (const auto& item : weighted) {
        cumulative += item.second;
        if (cumulative + tolerance >= target) return item.first;
    }
    return weighted.back().first;
}

double weighted_quantile_sorted(const std::vector<std::pair<double, double>>& weighted,
                                double probability) {
    if (weighted.empty()) return kNaN;
    if (weighted.size() == 1) return weighted.front().first;
    if (probability <= 0.0) return weighted.front().first;
    if (probability >= 1.0) return weighted.back().first;

    std::vector<std::pair<double, double>> use = weighted;
    double total = 0.0;
    bool positive = false;
    for (auto& item : use) {
        if (!(item.second > 0.0) || !std::isfinite(item.second)) {
            item.second = 0.0;
        } else {
            positive = true;
            total += item.second;
        }
    }
    if (!positive || total <= 0.0) {
        for (auto& item : use) item.second = 1.0;
        total = static_cast<double>(use.size());
    }
    const double mean_weight = total / static_cast<double>(use.size());
    const double h = probability * static_cast<double>(use.size() - 1) + 1.0;
    bool equal_weights = true;
    for (const auto& item : use) {
        if (std::abs(item.second - mean_weight) > 1e-11 * std::max(1.0, mean_weight)) {
            equal_weights = false;
            break;
        }
    }
    if (equal_weights) {
        const std::size_t lo = std::min(use.size() - 1,
                                        static_cast<std::size_t>(std::max(0.0, std::floor(h) - 1.0)));
        const std::size_t hi = std::min(use.size() - 1, lo + 1);
        const double gamma = h - std::floor(h);
        return use[lo].first + gamma * (use[hi].first - use[lo].first);
    }
    const double k = std::floor(h);
    const double gamma = h - k;
    const double v0 = unit_value_at_rank(use, total, mean_weight, k);
    const double v1 = unit_value_at_rank(use, total, mean_weight, k + 1.0);
    return v0 + gamma * (v1 - v0);
}

std::vector<std::pair<double, double>> make_weighted_points(
    const std::vector<PointValue>& points,
    WeightMode mode,
    std::int64_t repeat_override) {
    std::vector<std::pair<double, double>> weighted;
    weighted.reserve(points.size());
    for (const auto& point : points) {
        const double repeat = repeat_override > 0 ? static_cast<double>(repeat_override)
                                                   : static_cast<double>(std::max<std::int64_t>(1, point.repeat_count));
        double weight = 1.0;
        switch (mode) {
            case WeightMode::AreaRepeat: weight = std::max(1e-15, point.area_weight) * repeat; break;
            case WeightMode::AreaOnly: weight = std::max(1e-15, point.area_weight); break;
            case WeightMode::RepeatOnly: weight = repeat; break;
            case WeightMode::EqualPoint: weight = 1.0; break;
        }
        weighted.emplace_back(point.value, weight);
    }
    std::sort(weighted.begin(), weighted.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second < b.second;
    });
    return weighted;
}

}  // namespace

std::string weight_mode_name(WeightMode mode) {
    switch (mode) {
        case WeightMode::AreaRepeat: return "area_repeat";
        case WeightMode::AreaOnly: return "area_only";
        case WeightMode::RepeatOnly: return "repeat_only";
        case WeightMode::EqualPoint: return "equal_point";
    }
    return "area_repeat";
}

std::optional<WeightMode> parse_weight_mode(const std::string& text) {
    const std::string value = normalize_key(text);
    if (value == "arearepeat" || value == "area_repeat" || value == "areaxrepeat" || value == "default") {
        return WeightMode::AreaRepeat;
    }
    if (value == "area" || value == "areaonly" || value == "areaw" || value == "weight") {
        return WeightMode::AreaOnly;
    }
    if (value == "repeat" || value == "repeats" || value == "repeatonly") {
        return WeightMode::RepeatOnly;
    }
    if (value == "equal" || value == "point" || value == "equalpoint" || value == "unweighted") {
        return WeightMode::EqualPoint;
    }
    return std::nullopt;
}

double weighted_quantile(std::vector<std::pair<double, double>> values, double probability) {
    values.erase(std::remove_if(values.begin(), values.end(), [](const auto& item) {
        return !std::isfinite(item.first);
    }), values.end());
    std::sort(values.begin(), values.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second < b.second;
    });
    return weighted_quantile_sorted(values, probability);
}

double percentile_of_sorted(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return kNaN;
    if (sorted.size() == 1) return sorted.front();
    if (p <= 0.0) return sorted.front();
    if (p >= 1.0) return sorted.back();
    const double h = p * static_cast<double>(sorted.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(std::floor(h));
    const std::size_t hi = std::min(sorted.size() - 1, lo + 1);
    return sorted[lo] + (h - static_cast<double>(lo)) * (sorted[hi] - sorted[lo]);
}

Interval layer_interval(const std::vector<PointValue>& points,
                        WeightMode mode,
                        double probability,
                        double confidence,
                        int bootstrap_replicates,
                        std::uint64_t seed,
                        double repeat_override,
                        std::string* method_detail) {
    Interval interval;
    if (points.empty()) {
        interval.status = "no_valid_samples";
        interval.method = "none";
        return interval;
    }
    if (points.size() == 1) {
        interval.status = "single_sample_interval_unavailable";
        interval.method = "explicit_unavailable";
        if (method_detail) *method_detail = "one unique sample point; interval deliberately withheld";
        return interval;
    }

    const auto weighted = make_weighted_points(points, mode, static_cast<std::int64_t>(repeat_override));
    const double q = weighted_quantile_sorted(weighted, probability);
    if (!std::isfinite(q)) {
        interval.status = "quantile_unavailable";
        interval.method = "none";
        return interval;
    }

    const int reps = std::max(32, bootstrap_replicates);
    std::vector<double> bootstrap_values;
    bootstrap_values.reserve(static_cast<std::size_t>(reps));
    std::uint64_t state = seed ^ 0xA0761D6478BD642FULL;
    std::vector<std::pair<double, double>> sample;
    sample.reserve(points.size());
    for (int b = 0; b < reps; ++b) {
        sample.clear();
        for (std::size_t i = 0; i < points.size(); ++i) {
            const std::size_t pick = static_cast<std::size_t>(deterministic_unit(state) *
                                                              static_cast<double>(points.size()));
            const auto index = std::min(points.size() - 1, pick);
            const auto& point = points[index];
            const double repeat = repeat_override > 0 ? repeat_override
                                                      : static_cast<double>(std::max<std::int64_t>(1, point.repeat_count));
            double weight = 1.0;
            switch (mode) {
                case WeightMode::AreaRepeat: weight = std::max(1e-15, point.area_weight) * repeat; break;
                case WeightMode::AreaOnly: weight = std::max(1e-15, point.area_weight); break;
                case WeightMode::RepeatOnly: weight = repeat; break;
                case WeightMode::EqualPoint: weight = 1.0; break;
            }
            sample.emplace_back(point.value, weight);
        }
        std::sort(sample.begin(), sample.end(), [](const auto& a, const auto& b) {
            if (a.first != b.first) return a.first < b.first;
            return a.second < b.second;
        });
        bootstrap_values.push_back(weighted_quantile_sorted(sample, probability));
    }
    std::sort(bootstrap_values.begin(), bootstrap_values.end());
    const double alpha = std::max(0.0, std::min(1.0, 1.0 - confidence));
    const double boot_lo = percentile_of_sorted(bootstrap_values, alpha / 2.0);
    const double boot_hi = percentile_of_sorted(bootstrap_values, 1.0 - alpha / 2.0);

    // Distribution-free order-statistic interval.  Repeats within a sample are
    // not independent units, so the rank calculation uses unique sample
    // points, not repeat_count.
    std::vector<double> values;
    values.reserve(points.size());
    for (const auto& point : points) values.push_back(point.value);
    std::sort(values.begin(), values.end());
    const double n = static_cast<double>(values.size());
    const double z = inverse_normal_cdf(0.5 + confidence / 2.0);
    const double mean = n * probability;
    const double sd = std::sqrt(std::max(0.0, n * probability * (1.0 - probability)));
    std::size_t rank_lo = 1;
    std::size_t rank_hi = values.size();
    if (sd > 0.0) {
        const double raw_lo = std::floor(mean - z * sd) - 1.0;
        const double raw_hi = std::ceil(mean + z * sd) + 1.0;
        if (raw_lo > 1.0) rank_lo = static_cast<std::size_t>(raw_lo);
        if (raw_hi < static_cast<double>(values.size())) rank_hi = static_cast<std::size_t>(raw_hi);
    }
    rank_lo = std::max<std::size_t>(1, std::min(values.size(), rank_lo));
    rank_hi = std::max<std::size_t>(rank_lo, std::min(values.size(), rank_hi));
    const double order_lo = values[rank_lo - 1];
    const double order_hi = values[rank_hi - 1];

    interval.lower = std::min({boot_lo, order_lo, q});
    interval.upper = std::max({boot_hi, order_hi, q});
    if (!std::isfinite(interval.lower) || !std::isfinite(interval.upper)) {
        interval.lower = q;
        interval.upper = q;
    }
    interval.available = true;
    interval.status = "available";
    std::ostringstream detail;
    detail << "cluster_bootstrap+" << reps << ";order_stat_rank=" << rank_lo << ".." << rank_hi;
    interval.method = detail.str();
    if (method_detail) *method_detail = interval.method;
    return interval;
}

Interval combine_intervals(const std::vector<LayerResult>& layers,
                           std::size_t bootstrap_replicates,
                           double confidence,
                           std::uint64_t seed) {
    (void)bootstrap_replicates;
    (void)confidence;
    (void)seed;
    Interval result;
    double total_weight = 0.0;
    double lower_sum = 0.0;
    double upper_sum = 0.0;
    bool any_interval = false;
    for (const auto& layer : layers) {
        if (!layer.quantile_available || !std::isfinite(layer.quantile) || layer.composition_weight <= 0.0) {
            continue;
        }
        total_weight += layer.composition_weight;
        const double lo = layer.interval.available ? layer.interval.lower : layer.quantile;
        const double hi = layer.interval.available ? layer.interval.upper : layer.quantile;
        lower_sum += layer.composition_weight * lo;
        upper_sum += layer.composition_weight * hi;
        if (layer.interval.available) any_interval = true;
    }
    if (total_weight <= 0.0) {
        result.status = "no_composable_layers";
        result.method = "none";
        return result;
    }
    result.lower = lower_sum / total_weight;
    result.upper = upper_sum / total_weight;
    result.available = any_interval;
    result.status = any_interval ? "available" : "no_layer_interval_available";
    result.method = "area_weighted_interval_composition";
    return result;
}

}  // namespace soil
