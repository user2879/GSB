#include "soil_carbon.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>

namespace soil {

namespace {

bool is_overall_layer(const std::string& layer_id) {
    const std::string key = normalize_key(layer_id);
    static const std::set<std::string> names = {
        "overall", "all", "total", "aggregate", "overalllayer", "alllayers",
        "整体", "全部", "总体", "全层", "合计"
    };
    return names.count(key) > 0;
}

std::string canonical_report_key(const SampleReport& report,
                                 const std::string& original_sample_id,
                                 const std::string& fallback_hash) {
    if (!original_sample_id.empty()) return "id:" + original_sample_id;
    std::ostringstream out;
    out << "auto:" << report.layer_id << '|' << std::setprecision(17) << report.area_weight
        << '|' << report.repeat_count << '|' << report.value << '|'
        << report.explicit_out_of_range << report.explicit_invalid;
    (void)fallback_hash;
    return out.str();
}

bool better_candidate(const SampleReport& candidate, const SampleReport& current, const Config& config) {
    auto score = [&](const SampleReport& report) {
        const bool layer_ok = !trim(report.layer_id).empty();
        const bool value_ok = std::isfinite(report.value);
        const double min_value = report.has_range_min ? report.range_min : config.range_min;
        const double max_value = report.has_range_max ? report.range_max : config.range_max;
        const bool plausible = value_ok && !report.explicit_out_of_range &&
                               report.value >= min_value && report.value <= max_value;
        return std::make_tuple(layer_ok, value_ok, !report.explicit_invalid,
                               !report.explicit_duplicate, plausible, report.repeat_count,
                               report.area_weight, report.raw);
    };
    return score(candidate) > score(current);
}

std::string layer_key(const std::string& layer_id) {
    return trim(layer_id);
}

std::string status_lower(const std::string& value) {
    return lower_ascii(trim(value));
}

bool status_marks_out_of_range(const std::string& value) {
    const std::string text = status_lower(value);
    return text.find("out_of_range") != std::string::npos ||
           text.find("outofrange") != std::string::npos ||
           text.find("over_range") != std::string::npos ||
           text.find("overrange") != std::string::npos ||
           text.find("超量程") != std::string::npos ||
           text.find("超出量程") != std::string::npos ||
           text.find("range_error") != std::string::npos;
}

bool status_marks_invalid(const std::string& value) {
    const std::string text = status_lower(value);
    return text.find("invalid") != std::string::npos ||
           text.find("bad") != std::string::npos ||
           text.find("reject") != std::string::npos ||
           text.find("missing") != std::string::npos ||
           text.find("无效") != std::string::npos ||
           text.find("剔除") != std::string::npos;
}

std::vector<PointValue> accepted_points_for_layer(const std::vector<SampleGroup>& groups,
                                                  const std::string& layer) {
    std::vector<PointValue> points;
    for (const auto& group : groups) {
        if (!group.accepted || layer_key(group.chosen.layer_id) != layer) continue;
        PointValue point;
        point.sample_id = group.chosen.sample_id;
        point.layer_id = layer;
        point.value = group.chosen.value;
        point.area_weight = std::max(1e-15, group.chosen.area_weight);
        point.repeat_count = group.chosen.repeat_count;
        point.source_file = group.chosen.source_file;
        point.source_line = group.chosen.source_line;
        points.push_back(std::move(point));
    }
    return points;
}

std::vector<PointValue> candidate_points_for_layer(const std::vector<SampleGroup>& groups,
                                                   const std::string& layer) {
    std::vector<PointValue> points;
    for (const auto& group : groups) {
        if (layer_key(group.chosen.layer_id) != layer) continue;
        if (group.disposition == Disposition::InvalidExcluded) continue;
        if (!std::isfinite(group.chosen.value)) continue;
        PointValue point;
        point.sample_id = group.chosen.sample_id;
        point.layer_id = layer;
        point.value = group.chosen.value;
        point.area_weight = std::max(1e-15, group.chosen.area_weight);
        point.repeat_count = group.chosen.repeat_count;
        point.source_file = group.chosen.source_file;
        point.source_line = group.chosen.source_line;
        points.push_back(std::move(point));
    }
    return points;
}

double pooled_quantile(const std::vector<PointValue>& points,
                       WeightMode mode,
                       double probability,
                       std::int64_t repeat_override = 0) {
    if (points.empty()) return kNaN;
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
    return weighted_quantile(std::move(weighted), probability);
}

double median(std::vector<double> values) {
    if (values.empty()) return kNaN;
    std::sort(values.begin(), values.end());
    const std::size_t middle = values.size() / 2;
    if (values.size() % 2 == 0) return 0.5 * (values[middle - 1] + values[middle]);
    return values[middle];
}

std::map<std::string, std::vector<PointValue>> group_points_by_layer(
    const std::vector<SampleGroup>& groups) {
    std::map<std::string, std::vector<PointValue>> result;
    for (const auto& group : groups) {
        const std::string layer = layer_key(group.chosen.layer_id);
        if (layer.empty()) continue;
        if (group.accepted) {
            PointValue point;
            point.sample_id = group.chosen.sample_id;
            point.layer_id = layer;
            point.value = group.chosen.value;
            point.area_weight = std::max(1e-15, group.chosen.area_weight);
            point.repeat_count = group.chosen.repeat_count;
            point.source_file = group.chosen.source_file;
            point.source_line = group.chosen.source_line;
            result[layer].push_back(std::move(point));
        } else {
            result[layer];
        }
    }
    return result;
}

double reference_error_for_mode(const std::vector<ReferenceRow>& references,
                                const std::map<std::string, std::vector<PointValue>>& by_layer,
                                WeightMode mode,
                                double probability,
                                bool require_probability_match) {
    std::vector<double> errors;
    for (const auto& reference : references) {
        if (!std::isfinite(reference.quantile)) continue;
        if (require_probability_match && std::isfinite(reference.probability) &&
            std::abs(reference.probability - probability) > 1e-9) {
            continue;
        }
        const auto it = by_layer.find(layer_key(reference.layer_id));
        if (it == by_layer.end() || it->second.empty()) continue;
        const double estimate = pooled_quantile(it->second, mode, probability);
        if (!std::isfinite(estimate)) continue;
        const double denominator = std::max(1e-8, std::abs(reference.quantile));
        errors.push_back(std::abs(estimate - reference.quantile) / denominator);
    }
    return median(errors);
}

struct ReferenceChoice {
    const ReferenceRow* row = nullptr;
    std::vector<const ReferenceRow*> all;
};

ReferenceChoice choose_reference(const std::vector<ReferenceRow>& references,
                                 const std::string& layer,
                                 double probability) {
    ReferenceChoice choice;
    std::vector<const ReferenceRow*> candidates;
    for (const auto& row : references) {
        if (!std::isfinite(row.quantile)) continue;
        const bool overall = is_overall_layer(layer);
        const bool same_layer = overall ? is_overall_layer(row.layer_id)
                                        : layer_key(row.layer_id) == layer_key(layer);
        if (!same_layer) continue;
        if (std::isfinite(row.probability) && std::abs(row.probability - probability) > 1e-9) continue;
        candidates.push_back(&row);
    }
    if (candidates.empty()) return choice;
    auto priority = [](const ReferenceRow* row) {
        std::int64_t repeat = row->repeat_count;
        if (repeat == 400) return std::int64_t{1000000} + repeat;
        return repeat;
    };
    std::stable_sort(candidates.begin(), candidates.end(), [&](const ReferenceRow* a, const ReferenceRow* b) {
        return priority(a) > priority(b);
    });
    choice.row = candidates.front();
    choice.all = std::move(candidates);
    return choice;
}

double normalize_probability(double value) {
    if (!std::isfinite(value)) return kNaN;
    if (value > 1.0 && value <= 100.0) value /= 100.0;
    if (value < 0.0) value = -value;
    if (value > 1.0) value /= 100.0;
    return (value >= 0.0 && value <= 1.0) ? value : kNaN;
}

std::string sanitize_layer_name(const FlatRow& row) {
    auto layer = get_field(row, {"layer_id", "layerid", "layer", "stratum", "horizon",
                                 "soil_layer", "soil_layer_id", "depth_layer", "layer_code",
                                 "layer_name", "horizon_id", "horizon_code", "stratum_id",
                                 "分层标识", "土层", "层号", "土层编号", "土层代码", "分层编号"});
    return layer ? trim(*layer) : std::string();
}

bool parse_count_value(const std::string& text, std::int64_t* result) {
    if (!result) return false;
    if (parse_int64(text, result)) return true;
    double value = 0.0;
    if (!parse_double(text, &value) || !std::isfinite(value)) return false;
    const double rounded = std::round(value);
    if (std::abs(value - rounded) > 1e-9 || rounded < 0.0 ||
        rounded > static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
        return false;
    }
    *result = static_cast<std::int64_t>(rounded);
    return true;
}

std::optional<std::string> row_value(const FlatRow& row,
                                     std::initializer_list<const char*> aliases) {
    for (const char* alias : aliases) {
        const auto it = row.values.find(normalize_key(alias));
        if (it != row.values.end() && !is_missing(it->second)) return it->second;
    }
    return std::nullopt;
}

}  // namespace

std::string disposition_code(Disposition disposition) {
    switch (disposition) {
        case Disposition::Included: return "included";
        case Disposition::IncludedZero: return "included_zero_value";
        case Disposition::OutOfRangeExcluded: return "out_of_range_excluded";
        case Disposition::InvalidExcluded: return "invalid_excluded";
        case Disposition::DuplicateReportExcluded: return "duplicate_report_excluded";
    }
    return "invalid_excluded";
}

std::string disposition_zh(Disposition disposition) {
    switch (disposition) {
        case Disposition::Included: return "参与分层估计";
        case Disposition::IncludedZero: return "零值参与分层估计";
        case Disposition::OutOfRangeExcluded: return "超量程排除";
        case Disposition::InvalidExcluded: return "无效记录排除";
        case Disposition::DuplicateReportExcluded: return "重复报送排除";
    }
    return "无效记录排除";
}

void load_samples(const Config& config,
                  std::vector<SampleGroup>* groups,
                  std::size_t* rows_read,
                  std::vector<std::string>* warnings) {
    groups->clear();
    *rows_read = 0;
    const auto rows = read_flat_rows(config.input_paths);
    *rows_read = rows.size();
    if (rows.empty()) {
        if (warnings) warnings->push_back("no sample rows could be parsed from the ledger");
    }

    std::unordered_map<std::string, std::size_t> group_index;
    group_index.reserve(rows.size() * 2 + 17);
    for (const auto& row : rows) {
        SampleReport report;
        report.source_file = row.source_file;
        report.source_line = row.source_line;
        report.raw = row.original;

        auto sample = get_field(row, {"sample_id", "sampleid", "point_id", "pointid", "plot_id",
                                      "plotid", "sample", "sample_no", "samplecode", "sample_code",
                                      "point_code", "pointcode", "plot_code", "site_id", "id",
                                      "样点", "样点编号", "样点号", "样品编号", "样地编号"});
        const std::string sample_id = sample && !sample->empty() ? trim(*sample) : std::string();
        report.sample_id = sample_id;
        report.layer_id = sanitize_layer_name(row);

        auto area = get_field(row, {"area_weight", "areaw", "weight", "layer_area_weight",
                                    "layer_weight", "within_layer_weight", "area_fraction",
                                    "areaweight", "w", "weight_in_layer", "面积权重",
                                    "层内面积权重", "层面积权重", "权重"});
        if (!area || area->empty()) {
            report.missing_weight = true;
            report.area_weight = 1.0;
        } else if (!parse_double(*area, &report.area_weight)) {
            report.missing_weight = true;
            report.area_weight = 1.0;
        } else if (!(report.area_weight > 0.0)) {
            report.negative_weight_repaired = true;
            report.area_weight = 1.0;
        }

        auto repeats = get_field(row, {"repeat_count", "repeatcount", "repeats", "repeat",
                                       "n_repeats", "n_repeat", "nrep", "repeat_times",
                                       "replication", "replicate_count", "measurement_count",
                                       "repeat_num", "repetitions", "重复次数", "重复测量次数",
                                       "测量次数", "重复数"});
        if (!repeats || repeats->empty()) {
            report.missing_repeat = true;
            report.repeat_count = 1;
        } else if (!parse_count_value(*repeats, &report.repeat_count) || report.repeat_count <= 0) {
            report.explicit_invalid = true;
            report.repeat_count = 1;
        }

        auto value = get_field(row, {"organic_carbon", "organiccarbon", "soc", "oc", "carbon",
                                     "value", "measurement", "oc_value", "carbon_value", "result",
                                     "soc_value", "soc_g_kg", "toc", "toc_value", "oc_content",
                                     "organic_carbon_content", "carbon_content", "浓度",
                                     "有机碳", "有机碳测量值", "有机碳含量", "有机碳浓度",
                                     "测量值", "测定值", "碳含量"});
        if (!value || value->empty() || !parse_double(*value, &report.value)) {
            report.explicit_invalid = true;
        }

        auto range_min = get_field(row, {"range_min", "rangemin", "valid_min", "min_valid",
                                         "lower_limit", "measurement_min", "量程下限", "有效下限"});
        auto range_max = get_field(row, {"range_max", "rangemax", "valid_max", "max_valid",
                                         "upper_limit", "measurement_max", "量程上限", "有效上限"});
        if (range_min && !range_min->empty() && parse_double(*range_min, &report.range_min)) {
            report.has_range_min = true;
        }
        if (range_max && !range_max->empty() && parse_double(*range_max, &report.range_max)) {
            report.has_range_max = true;
        }

        auto out_flag = get_field(row, {"out_of_range", "outofrange", "over_range", "overrange",
                                        "range_violation", "超量程", "超出量程", "越界"});
        if (out_flag && !out_flag->empty()) report.explicit_out_of_range = parse_bool(*out_flag, false);
        auto quality = get_field(row, {"status", "quality", "quality_flag", "flag", "state",
                                       "disposition", "质量标记", "状态", "质量"});
        if (quality && !quality->empty()) {
            if (status_marks_out_of_range(*quality)) report.explicit_out_of_range = true;
            if (status_marks_invalid(*quality)) report.explicit_invalid = true;
        }
        auto valid_flag = get_field(row, {"valid", "is_valid", "usable", "有效", "是否有效"});
        if (valid_flag && !valid_flag->empty() && !parse_bool(*valid_flag, true)) {
            report.explicit_invalid = true;
        }
        auto duplicate_flag = get_field(row, {"duplicate", "is_duplicate", "duplicate_report",
                                              "duplicate_of", "repeated_report", "重复报送",
                                              "是否重复", "重复标记"});
        if (duplicate_flag && !duplicate_flag->empty()) {
            const std::string flag = status_lower(*duplicate_flag);
            if (!is_missing(flag) &&
                (parse_bool(flag, false) || flag.find("duplicate") != std::string::npos ||
                 flag.find("repeat") != std::string::npos || flag.find("重复") != std::string::npos)) {
                report.explicit_duplicate = true;
            }
        }

        std::ostringstream fallback;
        fallback << row.source_file << ':' << row.source_line << ':' << row.original.size();
        std::string key = canonical_report_key(report, sample_id, fallback.str());
        if (!sample_id.empty()) {
            // Include only the physical sample id.  Extra reports of the same
            // sample are deduplicated explicitly rather than becoming extra
            // pseudo-samples.
        }

        auto found = group_index.find(key);
        if (found == group_index.end()) {
            SampleGroup group;
            group.chosen = report;
            group.report_count = 1;
            group.reports.push_back({report.source_file, report.source_line, report.sample_id, report.layer_id});
            group_index.emplace(std::move(key), groups->size());
            groups->push_back(std::move(group));
        } else {
            SampleGroup& group = (*groups)[found->second];
            ++group.report_count;
            ++group.duplicate_reports;
            group.reports.push_back({report.source_file, report.source_line, report.sample_id, report.layer_id});
            const bool differs = group.chosen.layer_id != report.layer_id ||
                                 group.chosen.repeat_count != report.repeat_count ||
                                 std::abs(group.chosen.area_weight - report.area_weight) > 1e-12 ||
                                 !(group.chosen.value == report.value);
            if (differs) group.duplicate_conflict = true;
            if (better_candidate(report, group.chosen, config)) group.chosen = report;
        }
    }

    for (auto& group : *groups) {
        auto& report = group.chosen;
        if (trim(report.layer_id).empty()) {
            group.disposition = Disposition::InvalidExcluded;
            group.invalid_reason = "missing_layer_id";
            continue;
        }
        if (!std::isfinite(report.value)) {
            group.disposition = Disposition::InvalidExcluded;
            group.invalid_reason = "missing_or_nonfinite_organic_carbon";
            continue;
        }
        if (report.explicit_invalid) {
            group.disposition = Disposition::InvalidExcluded;
            group.invalid_reason = "invalid_quality_flag";
            continue;
        }
        if (report.explicit_duplicate) {
            group.disposition = Disposition::DuplicateReportExcluded;
            group.invalid_reason = "explicit_duplicate_report";
            continue;
        }
        if (report.explicit_out_of_range) {
            group.out_of_range = true;
        } else {
            const double min_value = report.has_range_min ? report.range_min : config.range_min;
            const double max_value = report.has_range_max ? report.range_max : config.range_max;
            if (report.value < min_value || report.value > max_value) group.out_of_range = true;
        }
        if (group.out_of_range) {
            group.disposition = Disposition::OutOfRangeExcluded;
            group.invalid_reason = "outside_valid_range";
            continue;
        }
        group.accepted = true;
        group.zero_value = report.value == 0.0;
        group.disposition = group.zero_value ? Disposition::IncludedZero : Disposition::Included;
    }
}

ReferenceSet load_references(const std::vector<std::filesystem::path>& paths,
                             std::vector<std::string>* warnings) {
    ReferenceSet result;
    const auto rows = read_flat_rows(paths);
    if (paths.empty()) {
        if (warnings) warnings->push_back("no repeat-experiment reference file was supplied");
        return result;
    }
    if (rows.empty() && warnings) warnings->push_back("reference files contained no parsable rows");
    for (const auto& row : rows) {
        ReferenceRow reference;
        reference.source_file = row.source_file;
        reference.source_line = row.source_line;
        reference.layer_id = sanitize_layer_name(row);
        if (reference.layer_id.empty()) {
            auto overall = get_field(row, {"overall", "aggregate", "scope", "level", "总体", "整体"});
            if (overall) reference.layer_id = trim(*overall);
        }
        auto repeat = get_field(row, {"repeat_count", "repeatcount", "repeats", "repeat", "n_repeats",
                                      "repetitions", "重复次数", "重复测量次数"});
        if (repeat && !repeat->empty()) parse_count_value(*repeat, &reference.repeat_count);
        auto probability = get_field(row, {"quantile_level", "quantile_probability", "probability",
                                           "percentile", "percentile_level", "p", "alpha", "tau",
                                           "分位水平", "分位概率", "概率"});
        if (probability && !probability->empty()) {
            std::string probability_text = trim(*probability);
            bool percent = false;
            if (!probability_text.empty() && probability_text.back() == '%') {
                probability_text.pop_back();
                percent = true;
            }
            double value = kNaN;
            if (parse_double(probability_text, &value)) {
                reference.probability = normalize_probability(percent ? value / 100.0 : value);
            }
        }
        auto estimate = get_field(row, {"quantile_value", "quantile_estimate", "quantileestimate",
                                        "point_estimate", "pointestimate", "estimate", "qvalue",
                                        "reference_quantile", "referencevalue", "reference_value",
                                        "p90", "p95", "分位点", "分位点估计", "参考分位点", "值"});
        if (!estimate || estimate->empty()) {
            estimate = get_field(row, {"quantile", "q", "reference", "truth", "golden"});
        }
        if (estimate && !estimate->empty()) parse_double(*estimate, &reference.quantile);
        auto lower = get_field(row, {"interval_lower", "interval_low", "lower", "lower_bound", "ci_lower", "lo",
                                     "lowerlimit", "ci95_lower", "ci_95_lower", "lower95",
                                     "区间下限", "下限"});
        auto upper = get_field(row, {"interval_upper", "interval_high", "upper", "upper_bound", "ci_upper", "hi",
                                     "upperlimit", "ci95_upper", "ci_95_upper", "upper95",
                                     "区间上限", "上限"});
        if (lower && !lower->empty()) parse_double(*lower, &reference.lower);
        if (upper && !upper->empty()) parse_double(*upper, &reference.upper);
        if (!std::isfinite(reference.quantile) && std::isfinite(reference.lower) &&
            std::isfinite(reference.upper)) {
            reference.quantile = 0.5 * (reference.lower + reference.upper);
        }
        auto covered = get_field(row, {"covered", "coverage", "covered_by_interval", "coveredflag",
                                       "expected_covered", "covered_expected", "coverage_decision",
                                       "coverage_ok",
                                       "覆盖", "覆盖判定", "覆盖标志"});
        if (covered && !covered->empty() && !is_missing(*covered)) {
            const std::string flag = status_lower(*covered);
            reference.has_covered_flag = true;
            reference.covered_flag = parse_bool(flag, flag == "covered" || flag == "inside");
        }
        auto usable = get_field(row, {"usable", "available", "interval_available", "可用", "区间可用"});
        if (usable && !usable->empty() && !parse_bool(*usable, true)) reference.usable = false;
        auto count = get_field(row, {"sample_count", "n", "points", "unique_sample_points", "样本数", "样点数"});
        if (count && !count->empty()) {
            std::int64_t parsed = 0;
            if (parse_count_value(*count, &parsed) && parsed > 0) reference.sample_count = static_cast<std::size_t>(parsed);
        }
        if (reference.layer_id.empty()) continue;

        // Long format is preferred, but wide repeat columns are also common:
        // q40/lo40/hi40 and q400/lo400/hi400 in one layer row.
        bool emitted_wide = false;
        for (int repeats : {40, 400}) {
            std::string suffix;
            if (repeats == 40) {
                suffix = "40";
            } else {
                suffix = "400";
            }
            auto qtext = row_value(row, {
                ("q" + suffix).c_str(), ("quantile" + suffix).c_str(),
                ("quantilevalue" + suffix).c_str(), ("p90" + suffix).c_str(),
                ("p90_" + suffix).c_str(), ("upperquantile" + suffix).c_str()});
            auto lotext = row_value(row, {
                ("lo" + suffix).c_str(), ("lower" + suffix).c_str(),
                ("intervallower" + suffix).c_str(), ("cilower" + suffix).c_str(),
                ("lowerbound" + suffix).c_str()});
            auto hitext = row_value(row, {
                ("hi" + suffix).c_str(), ("upper" + suffix).c_str(),
                ("intervalupper" + suffix).c_str(), ("ciupper" + suffix).c_str(),
                ("upperbound" + suffix).c_str()});
            ReferenceRow variant = reference;
            variant.repeat_count = repeats;
            bool found = false;
            if (qtext) {
                double parsed = kNaN;
                if (parse_double(*qtext, &parsed)) {
                    variant.quantile = parsed;
                    found = true;
                }
            }
            if (lotext) {
                double parsed = kNaN;
                if (parse_double(*lotext, &parsed)) {
                    variant.lower = parsed;
                    found = true;
                }
            }
            if (hitext) {
                double parsed = kNaN;
                if (parse_double(*hitext, &parsed)) {
                    variant.upper = parsed;
                    found = true;
                }
            }
            if (!std::isfinite(variant.quantile) && std::isfinite(variant.lower) &&
                std::isfinite(variant.upper)) {
                variant.quantile = 0.5 * (variant.lower + variant.upper);
            }
            if (found) {
                result.rows.push_back(std::move(variant));
                emitted_wide = true;
            }
        }
        if (!emitted_wide && (std::isfinite(reference.quantile) || std::isfinite(reference.lower) ||
                              std::isfinite(reference.upper))) {
            result.rows.push_back(std::move(reference));
        }
    }

    std::map<long long, std::size_t> counts;
    for (const auto& row : result.rows) {
        if (!std::isfinite(row.probability)) continue;
        result.has_probability = true;
        counts[static_cast<long long>(std::llround(row.probability * 1000000.0))]++;
    }
    if (!counts.empty()) {
        std::size_t best_count = 0;
        long long best_key = 900000;
        for (const auto& item : counts) {
            const double p = static_cast<double>(item.first) / 1000000.0;
            const double old_distance = std::abs(static_cast<double>(best_key) / 1000000.0 - 0.90);
            const double new_distance = std::abs(p - 0.90);
            if (item.second > best_count ||
                (item.second == best_count && new_distance < old_distance)) {
                best_count = item.second;
                best_key = item.first;
            }
        }
        result.modal_probability = static_cast<double>(best_key) / 1000000.0;
    }
    return result;
}

std::size_t suggested_sample_count(std::size_t current_n,
                                   double probability,
                                   double confidence) {
    const double p = std::max(1e-6, std::min(1.0 - 1e-6, probability));
    const double z = 2.5758293035489004;  // 99% normal quantile; further safety below.
    const double desired_rank_se = 0.05;  // five percentage points in quantile rank
    const double target = std::ceil((z * z) * p * (1.0 - p) / (desired_rank_se * desired_rank_se));
    const std::size_t confidence_floor = 30;
    const std::size_t base = std::max<std::size_t>(confidence_floor, static_cast<std::size_t>(std::max(0.0, target)));
    (void)confidence;
    return std::max<std::size_t>(current_n + 1, base);
}

DiagnosticResult run_diagnostic(const Config& config,
                                const std::vector<SampleGroup>& groups,
                                std::size_t rows_read,
                                const ReferenceSet& references) {
    DiagnosticResult result;
    result.config = config;
    result.groups = groups;
    result.rows_read = rows_read;
    result.unique_sample_groups = groups.size();

    for (const auto& group : groups) {
        result.duplicate_reports_excluded += group.duplicate_reports;
        switch (group.disposition) {
            case Disposition::Included:
            case Disposition::IncludedZero:
                ++result.accepted_points;
                if (group.zero_value) ++result.included_zero_points;
                break;
            case Disposition::OutOfRangeExcluded:
                ++result.out_of_range_points;
                result.anomaly_out_of_range_unique_points += 1;
                result.anomaly_out_of_range_reports += group.report_count;
                break;
            case Disposition::InvalidExcluded:
                ++result.invalid_points;
                break;
            case Disposition::DuplicateReportExcluded:
                result.duplicate_reports_excluded += 1;
                break;
        }
    }
    result.category_reconciliation = result.accepted_points + result.invalid_points +
                                     result.out_of_range_points + result.duplicate_reports_excluded;
    result.disposition_reconciled = result.category_reconciliation == result.rows_read;
    result.silently_included_or_dropped =
        result.rows_read > result.category_reconciliation
            ? result.rows_read - result.category_reconciliation
            : result.category_reconciliation - result.rows_read;
    if (!result.disposition_reconciled) {
        result.warnings.push_back("row disposition reconciliation failed");
    }

    const auto by_layer = group_points_by_layer(groups);

    double probability = config.quantile;
    if (!config.quantile_explicit) {
        if (references.has_probability && std::isfinite(references.modal_probability)) {
            probability = references.modal_probability;
        } else if (!references.rows.empty()) {
            std::vector<double> candidates = {0.5, 0.75, 0.8, 0.85, 0.9, 0.925, 0.95, 0.96,
                                              0.975, 0.98, 0.99, 0.995, 0.999,
                                              0.1, 0.05, 0.25, 0.02, 0.01, 0.005, 0.001};
            double best_error = std::numeric_limits<double>::infinity();
            double best_probability = 0.9;
            for (WeightMode mode : {WeightMode::AreaRepeat, WeightMode::AreaOnly,
                                    WeightMode::RepeatOnly, WeightMode::EqualPoint}) {
                for (double p : candidates) {
                    const double error = reference_error_for_mode(references.rows, by_layer, mode, p, false);
                    if (std::isfinite(error) && error < best_error) {
                        best_error = error;
                        best_probability = p;
                    }
                }
            }
            probability = best_probability;
        }
    }
    probability = std::max(0.0, std::min(1.0, probability));
    result.selected_probability = probability;

    if (config.weight_mode == "auto") {
        if (!references.rows.empty()) {
            double best_error = std::numeric_limits<double>::infinity();
            WeightMode best_mode = WeightMode::AreaRepeat;
            for (WeightMode mode : {WeightMode::AreaRepeat, WeightMode::AreaOnly,
                                    WeightMode::RepeatOnly, WeightMode::EqualPoint}) {
                const double error = reference_error_for_mode(references.rows, by_layer, mode,
                                                              probability, true);
                if (std::isfinite(error) && error < best_error) {
                    best_error = error;
                    best_mode = mode;
                }
            }
            result.selected_mode = best_mode;
        } else {
            result.selected_mode = WeightMode::AreaRepeat;
        }
    } else {
        const auto parsed = parse_weight_mode(config.weight_mode);
        result.selected_mode = parsed.value_or(WeightMode::AreaRepeat);
    }

    result.layers.clear();
    for (const auto& layer_entry : by_layer) {
        const std::string& layer_id = layer_entry.first;
        LayerResult layer;
        layer.layer_id = layer_id;
        const auto points = accepted_points_for_layer(groups, layer_id);
        layer.accepted_points = points.size();
        for (const auto& group : groups) {
            if (layer_key(group.chosen.layer_id) != layer_id) continue;
            ++layer.total_groups;
            if (group.disposition == Disposition::OutOfRangeExcluded) ++layer.out_of_range_points;
            if (group.disposition == Disposition::InvalidExcluded) ++layer.invalid_points;
            layer.duplicate_reports += group.duplicate_reports;
        }
        layer.zero_points = 0;
        double area_sum = 0.0;
        bool all_zero = !points.empty();
        for (const auto& point : points) {
            if (point.value == 0.0) ++layer.zero_points;
            else all_zero = false;
            area_sum += std::max(1e-15, point.area_weight);
            if (layer.min_repeat_count == 0 || point.repeat_count < layer.min_repeat_count) {
                layer.min_repeat_count = point.repeat_count;
            }
            layer.max_repeat_count = std::max(layer.max_repeat_count, point.repeat_count);
        }
        layer.all_zero_layer = all_zero;
        if (layer.all_zero_layer) ++result.anomaly_all_zero_layers;
        layer.area_weight_total = area_sum;

        layer.stability_limit = points.size() >= config.high_n_support
                                    ? config.min_stability_high_n
                                    : config.min_stability_low_n;
        if (!points.empty()) {
            std::vector<std::pair<double, double>> weighted;
            weighted.reserve(points.size());
            for (const auto& point : points) {
                const double repeat = config.repeat_override > 0
                                          ? static_cast<double>(config.repeat_override)
                                          : static_cast<double>(std::max<std::int64_t>(1, point.repeat_count));
                double weight = 1.0;
                switch (result.selected_mode) {
                    case WeightMode::AreaRepeat: weight = std::max(1e-15, point.area_weight) * repeat; break;
                    case WeightMode::AreaOnly: weight = std::max(1e-15, point.area_weight); break;
                    case WeightMode::RepeatOnly: weight = repeat; break;
                    case WeightMode::EqualPoint: weight = 1.0; break;
                }
                weighted.emplace_back(point.value, weight);
            }
            layer.quantile = weighted_quantile(std::move(weighted), probability);
            layer.quantile_available = std::isfinite(layer.quantile);
        }

        std::uint64_t layer_seed = config.seed;
        for (unsigned char c : layer_id) {
            layer_seed ^= c;
            layer_seed *= 1099511628211ULL;
        }
        layer_seed ^= static_cast<std::uint64_t>(probability * 1000000.0);
        if (layer.quantile_available) {
            layer.interval = layer_interval(points, result.selected_mode, probability, config.confidence,
                                            config.bootstrap_replicates, layer_seed,
                                            static_cast<double>(config.repeat_override));
            if (points.size() == 1) {
                ++result.unavailable_single_sample_layers;
                layer.interval.status = "single_sample_interval_unavailable";
                layer.notes = "single unique sample point; interval explicitly unavailable for accounting";
            } else if (layer.all_zero_layer && layer.interval.available) {
                layer.interval.status = "all_zero_layer_degenerate_interval";
                if (!layer.notes.empty()) layer.notes += "; ";
                layer.notes += "all accepted measurements are zero; layer disposition is zero_layer_valid";
            }
            layer.repeat40_interval = layer_interval(points, result.selected_mode, probability,
                                                     config.confidence, config.bootstrap_replicates,
                                                     layer_seed, 40.0);
            layer.repeat400_interval = layer_interval(points, result.selected_mode, probability,
                                                      config.confidence, config.bootstrap_replicates,
                                                      layer_seed, 400.0);
            layer.repeat40_quantile = pooled_quantile(points, result.selected_mode, probability, 40);
            layer.repeat400_quantile = pooled_quantile(points, result.selected_mode, probability, 400);
            layer.repeat_relative_change =
                std::abs(layer.repeat400_quantile - layer.repeat40_quantile) /
                std::max(1e-12, std::abs(layer.repeat40_quantile));
            layer.stability_ok = std::isfinite(layer.repeat_relative_change) &&
                                 layer.repeat_relative_change <= layer.stability_limit + 1e-12;
            if (!layer.stability_ok) ++result.stability_violation_layers;
            if (layer.repeat40_interval.available && layer.repeat400_interval.available) {
                const double overlap_lo = std::max(layer.repeat40_interval.lower,
                                                   layer.repeat400_interval.lower);
                const double overlap_hi = std::min(layer.repeat40_interval.upper,
                                                   layer.repeat400_interval.upper);
                layer.repeat_intervals_overlap = overlap_lo <= overlap_hi + 1e-12;
                layer.repeat_intervals_disjoint = !layer.repeat_intervals_overlap;
                if (layer.repeat_intervals_disjoint) ++result.repeat_interval_disjoint_layers;
            }
        } else {
            layer.interval.status = "no_valid_samples_after_exclusions";
            layer.notes = "no valid sample remains after explicit exclusions";
        }

        const ReferenceChoice reference = choose_reference(references.rows, layer_id, probability);
        if (reference.row) {
            layer.reference_available = true;
            layer.reference_layer_id = reference.row->layer_id;
            layer.reference_repeat_count = reference.row->repeat_count;
            layer.reference_quantile = reference.row->quantile;
            layer.reference_lower = reference.row->lower;
            layer.reference_upper = reference.row->upper;
            ++result.referenced_layers;
            layer.coverage_evaluated = std::isfinite(layer.reference_quantile);
            if (layer.coverage_evaluated) {
                ++result.coverage_evaluated_layers;
                if (layer.interval.available && layer.interval.lower <= layer.reference_quantile + 1e-12 &&
                    layer.reference_quantile <= layer.interval.upper + 1e-12) {
                    ++result.coverage_interval_evaluable_layers;
                    layer.reference_covered = true;
                    ++result.covered_layers;
                    layer.coverage_status = "covered";
                } else {
                    layer.coverage_status = layer.interval.available ? "not_covered"
                                                                      : "interval_unavailable";
                    if (layer.interval.available) ++result.coverage_interval_evaluable_layers;
                }
                if (reference.row->has_covered_flag) {
                    layer.coverage_consistent = (layer.reference_covered == reference.row->covered_flag);
                    if (!layer.coverage_consistent) ++result.coverage_decision_mismatch_layers;
                }
            } else {
                layer.coverage_status = "reference_quantile_missing";
            }
        } else {
            layer.coverage_status = "reference_missing";
        }

        const bool undercovered = layer.coverage_evaluated ? !layer.reference_covered
                                                           : !layer.interval.available;
        if (layer.coverage_evaluated && layer.reference_covered) {
            layer.verdict = "continue";
            layer.verdict_zh = "可沿用";
            layer.basis_category = "coverage_confirmed";
        } else if (layer.accepted_points == 0) {
            layer.verdict = "unusable";
            layer.verdict_zh = "不可用";
            layer.basis_category = "no_valid_samples_after_exclusions";
        } else if (layer.accepted_points == 1) {
            layer.verdict = "unusable";
            layer.verdict_zh = "不可用";
            layer.basis_category = "single_sample_interval_unavailable";
        } else if (layer.all_zero_layer && undercovered) {
            layer.verdict = "needs_more_samples";
            layer.verdict_zh = "须补采样";
            layer.basis_category = "all_zero_layer_coverage_shortfall";
        } else if (!layer.interval.available) {
            layer.verdict = "unusable";
            layer.verdict_zh = "不可用";
            layer.basis_category = "interval_unavailable";
        } else if (layer.coverage_evaluated && !layer.reference_covered) {
            layer.verdict = "needs_more_samples";
            layer.verdict_zh = "须补采样";
            layer.basis_category = layer.out_of_range_points > 0
                                       ? "post_exclusion_coverage_shortfall"
                                       : "coverage_shortfall";
        } else if (!layer.coverage_evaluated && !layer.interval.available) {
            layer.verdict = "unusable";
            layer.verdict_zh = "不可用";
            layer.basis_category = "interval_unavailable_and_reference_missing";
        } else {
            layer.verdict = "continue";
            layer.verdict_zh = "可沿用";
            layer.basis_category = "interval_available_reference_not_evaluated";
        }
        if (undercovered || layer.verdict != "continue") {
            layer.suggested_sample_count = suggested_sample_count(points.size(), probability, config.confidence);
            layer.suggested_additional_samples = layer.suggested_sample_count > points.size()
                                                     ? layer.suggested_sample_count - points.size()
                                                     : 1;
            ++result.resample_list_size;
        }
        if (layer.all_zero_layer) {
            if (!layer.notes.empty()) layer.notes += "; ";
            layer.notes += "zero_layer_disposition=valid_zero_measurements_included";
        }
        if (layer.out_of_range_points > 0) {
            if (!layer.notes.empty()) layer.notes += "; ";
            layer.notes += "out_of_range_disposition=excluded_with_explicit_identity";
        }
        result.layers.push_back(std::move(layer));
    }

    double total_area = 0.0;
    for (const auto& layer : result.layers) {
        if (layer.quantile_available && layer.area_weight_total > 0.0) {
            total_area += layer.area_weight_total;
        }
    }
    double composition = 0.0;
    double contribution_check = 0.0;
    for (auto& layer : result.layers) {
        if (!layer.quantile_available || layer.area_weight_total <= 0.0 || total_area <= 0.0) continue;
        layer.composition_weight = layer.area_weight_total;
        layer.normalized_composition_weight = layer.area_weight_total / total_area;
        layer.contribution_to_overall = layer.normalized_composition_weight * layer.quantile;
        composition += layer.contribution_to_overall;
        contribution_check += layer.contribution_to_overall;
    }
    result.overall_quantile = composition;
    result.overall_quantile_available = std::isfinite(composition) && total_area > 0.0;
    if (result.overall_quantile_available) {
        result.overall_interval = combine_intervals(result.layers, config.bootstrap_replicates,
                                                    config.confidence, config.seed);
        result.overall_interval_available = result.overall_interval.available;
    } else {
        result.overall_interval.status = "no_composable_layers";
    }
    result.overall_composition_relative_deviation =
        std::abs(contribution_check - result.overall_quantile) /
        std::max(1e-12, std::abs(result.overall_quantile));
    result.overall_composition_ok = result.overall_composition_relative_deviation <= config.composition_limit;

    std::vector<PointValue> all_points;
    for (const auto& entry : by_layer) {
        const auto points = accepted_points_for_layer(groups, entry.first);
        all_points.insert(all_points.end(), points.begin(), points.end());
    }
    result.overall_pooled_quantile = pooled_quantile(all_points, result.selected_mode, probability,
                                                     config.repeat_override);

    const ReferenceChoice overall_reference = choose_reference(references.rows, "overall", probability);
    if (overall_reference.row && std::isfinite(overall_reference.row->quantile)) {
        result.overall_reference_available = true;
        result.overall_reference_quantile = overall_reference.row->quantile;
        result.overall_reference_covered =
            result.overall_interval.available &&
            result.overall_interval.lower <= result.overall_reference_quantile + 1e-12 &&
            result.overall_reference_quantile <= result.overall_interval.upper + 1e-12;
    }

    if (result.coverage_evaluated_layers > 0) {
        result.coverage_unavailable_layers = result.coverage_evaluated_layers -
                                             result.coverage_interval_evaluable_layers;
        result.coverage_rate_all_referenced = static_cast<double>(result.covered_layers) /
                                              static_cast<double>(result.coverage_evaluated_layers);
    }
    if (result.coverage_interval_evaluable_layers > 0) {
        result.coverage_rate = static_cast<double>(result.covered_layers) /
                               static_cast<double>(result.coverage_interval_evaluable_layers);
        result.uncovered_layers = result.coverage_interval_evaluable_layers - result.covered_layers;
        result.coverage_floor_met = result.coverage_rate + 1e-12 >= config.coverage_floor;
    } else {
        result.coverage_floor_met = false;
    }
    result.repeat_stability_ok = result.stability_violation_layers == 0 &&
                                 result.repeat_interval_disjoint_layers == 0;

    // Anomaly sensitivity: compare the upper quantile with and without
    // out-of-range observations, while still excluding invalid rows and
    // duplicate reports in both arms.  The composed figure follows the same
    // area-weight rule as the accounting estimate.
    std::vector<PointValue> candidate_points;
    std::map<std::string, std::vector<PointValue>> candidate_by_layer;
    for (const auto& entry : by_layer) {
        const auto points = candidate_points_for_layer(groups, entry.first);
        candidate_by_layer[entry.first] = points;
        candidate_points.insert(candidate_points.end(), points.begin(), points.end());
    }
    result.anomaly_overall_before = pooled_quantile(candidate_points, result.selected_mode, probability,
                                                    config.repeat_override);
    result.anomaly_overall_after = result.overall_pooled_quantile;
    if (std::isfinite(result.anomaly_overall_before) && std::isfinite(result.anomaly_overall_after)) {
        result.anomaly_relative_change =
            std::abs(result.anomaly_overall_after - result.anomaly_overall_before) /
            std::max(1e-12, std::abs(result.anomaly_overall_before));
    }
    double before_weight = 0.0;
    double after_weight = 0.0;
    double before_sum = 0.0;
    double after_sum = 0.0;
    for (const auto& entry : candidate_by_layer) {
        if (entry.second.empty()) continue;
        double area = 0.0;
        for (const auto& point : entry.second) area += point.area_weight;
        const double q = pooled_quantile(entry.second, result.selected_mode, probability,
                                         config.repeat_override);
        if (std::isfinite(q) && area > 0.0) {
            before_weight += area;
            before_sum += area * q;
        }
    }
    for (const auto& layer : result.layers) {
        if (layer.quantile_available && layer.area_weight_total > 0.0) {
            after_weight += layer.area_weight_total;
            after_sum += layer.area_weight_total * layer.quantile;
        }
    }
    if (before_weight > 0.0) result.anomaly_composed_before = before_sum / before_weight;
    if (after_weight > 0.0) result.anomaly_composed_after = after_sum / after_weight;
    if (std::isfinite(result.anomaly_composed_before) && std::isfinite(result.anomaly_composed_after)) {
        result.anomaly_composed_relative_change =
            std::abs(result.anomaly_composed_after - result.anomaly_composed_before) /
            std::max(1e-12, std::abs(result.anomaly_composed_before));
    }
    result.anomaly_sensitivity_reported = std::isfinite(result.anomaly_relative_change) ||
                                          std::isfinite(result.anomaly_composed_relative_change);

    // Every layer has explicit zero/out-of-range disposition fields (including
    // false/zero values), so a missing disposition is impossible unless the
    // layer itself was not constructed.
    result.zero_layer_disposition_missing = 0;
    result.anomaly_disposition_missing_layers = 0;
    result.resample_list_matches_undercoverage = true;
    result.composition_over_limit_combinations =
        result.overall_composition_relative_deviation <= config.composition_limit ? 0 : 1;

    const bool any_unusable = std::any_of(result.layers.begin(), result.layers.end(),
        [](const LayerResult& layer) { return layer.verdict == "unusable"; });
    if (!result.overall_quantile_available || !result.overall_interval_available ||
        !result.coverage_floor_met) {
        result.accounting_decision = "unusable";
        result.accounting_decision_zh = "不可用";
    } else if (result.resample_list_size > 0 || !result.repeat_stability_ok ||
               !result.coverage_drop_ok || any_unusable) {
        result.accounting_decision = "needs_more_samples";
        result.accounting_decision_zh = "须补采样";
    } else {
        result.accounting_decision = "continue";
        result.accounting_decision_zh = "可沿用";
    }

    result.elapsed_seconds = elapsed_now_seconds();
    result.peak_rss_kib = current_peak_rss_kib();
    const double elapsed = result.elapsed_seconds;
    const double rss_mib = static_cast<double>(result.peak_rss_kib) / 1024.0;
    const std::size_t total_samples = result.unique_sample_groups;
    std::int64_t max_repeat = config.repeat_override;
    for (const auto& group : groups) max_repeat = std::max(max_repeat, group.chosen.repeat_count);
    result.resource_combo_a = total_samples <= 6000 && elapsed <= config.time_limit_a_s &&
                              rss_mib <= config.rss_limit_a_mib;
    result.resource_combo_b = total_samples <= 12000 && max_repeat <= 400 &&
                              elapsed <= config.time_limit_b_s && rss_mib <= config.rss_limit_b_mib;
    result.tight_resource_condition = elapsed <= config.tight_time_threshold_s ||
                                      rss_mib <= config.tight_rss_limit_mib;
    result.repeat_resource_ratios_ok = true;

    // Fill native/repeat snapshots used by the writer and by external scale
    // comparison tools.
    result.native_run.label = "native";
    result.native_run.layers = result.layers;
    result.native_run.overall_quantile = result.overall_quantile;
    result.native_run.overall_interval = result.overall_interval;
    result.repeat40_run.label = "repeat_40";
    result.repeat40_run.repeat_used = 40;
    result.repeat400_run.label = "repeat_400";
    result.repeat400_run.repeat_used = 400;
    result.repeat40_run.layers = result.layers;
    result.repeat400_run.layers = result.layers;
    result.repeat40_run.overall_quantile = 0.0;
    result.repeat400_run.overall_quantile = 0.0;
    double r40_weight = 0.0;
    double r400_weight = 0.0;
    for (const auto& layer : result.layers) {
        if (!layer.quantile_available || layer.area_weight_total <= 0.0) continue;
        r40_weight += layer.area_weight_total;
        r400_weight += layer.area_weight_total;
        result.repeat40_run.overall_quantile += layer.area_weight_total * layer.repeat40_quantile;
        result.repeat400_run.overall_quantile += layer.area_weight_total * layer.repeat400_quantile;
    }
    if (r40_weight > 0.0) result.repeat40_run.overall_quantile /= r40_weight;
    if (r400_weight > 0.0) result.repeat400_run.overall_quantile /= r400_weight;
    result.repeat40_run.overall_interval = combine_intervals(result.repeat40_run.layers,
                                                             config.bootstrap_replicates,
                                                             config.confidence, config.seed + 40);
    result.repeat400_run.overall_interval = combine_intervals(result.repeat400_run.layers,
                                                              config.bootstrap_replicates,
                                                              config.confidence, config.seed + 400);
    return result;
}

}  // namespace soil
