#include "soil_carbon.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <locale>
#include <map>
#include <set>
#include <sstream>

namespace soil {

namespace {

std::string number(double value, int precision = 12) {
    if (!std::isfinite(value)) return "NA";
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(precision) << value;
    return out.str();
}

std::string integer(std::size_t value) {
    return std::to_string(value);
}

std::string csv_escape(const std::string& text) {
    if (text.find_first_of(",\"\n\r") == std::string::npos) return text;
    std::string out = "\"";
    for (char c : text) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

class Csv {
public:
    Csv(std::filesystem::path path, std::vector<std::string> header)
        : out_(path), header_(std::move(header)) {
        write(header_);
    }
    bool ok() const { return static_cast<bool>(out_); }
    void write(const std::vector<std::string>& fields) {
        for (std::size_t i = 0; i < fields.size(); ++i) {
            if (i) out_ << ',';
            out_ << csv_escape(fields[i]);
        }
        out_ << '\n';
    }

private:
    std::ofstream out_;
    std::vector<std::string> header_;
};

Json jnum(double value) {
    if (!std::isfinite(value)) return Json();
    return Json(value);
}

Json jstr(const std::string& value) { return Json(value); }
Json jbool(bool value) { return Json(value); }
Json jint(std::size_t value) { return Json(static_cast<double>(value)); }

double point_weight(const PointValue& point, WeightMode mode, std::int64_t repeat_override = 0) {
    const double repeat = repeat_override > 0 ? static_cast<double>(repeat_override)
                                               : static_cast<double>(std::max<std::int64_t>(1, point.repeat_count));
    switch (mode) {
        case WeightMode::AreaRepeat: return std::max(1e-15, point.area_weight) * repeat;
        case WeightMode::AreaOnly: return std::max(1e-15, point.area_weight);
        case WeightMode::RepeatOnly: return repeat;
        case WeightMode::EqualPoint: return 1.0;
    }
    return 1.0;
}

std::vector<PointValue> accepted_points(const DiagnosticResult& result, const std::string& layer) {
    std::vector<PointValue> points;
    for (const auto& group : result.groups) {
        if (!group.accepted || trim(group.chosen.layer_id) != layer) continue;
        PointValue point;
        point.sample_id = group.chosen.sample_id;
        point.layer_id = layer;
        point.value = group.chosen.value;
        point.area_weight = group.chosen.area_weight;
        point.repeat_count = group.chosen.repeat_count;
        point.source_file = group.chosen.source_file;
        point.source_line = group.chosen.source_line;
        points.push_back(std::move(point));
    }
    return points;
}

bool layer_undercovered(const LayerResult& layer) {
    return layer.coverage_evaluated ? !layer.reference_covered : !layer.interval.available;
}

std::vector<std::string> out_of_range_ids(const DiagnosticResult& result,
                                          const std::string& layer,
                                          std::size_t limit = 20) {
    std::vector<std::string> ids;
    for (const auto& group : result.groups) {
        if (group.disposition != Disposition::OutOfRangeExcluded) continue;
        if (trim(group.chosen.layer_id) != layer) continue;
        if (ids.size() >= limit) break;
        ids.push_back(group.chosen.sample_id.empty() ? "(no sample id)" : group.chosen.sample_id);
    }
    return ids;
}

std::string join(const std::vector<std::string>& values, const std::string& separator) {
    std::string out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out += separator;
        out += values[i];
    }
    return out;
}

std::string yes_no(bool value) { return value ? "true" : "false"; }

}  // namespace

bool write_outputs(const DiagnosticResult& result,
                   const std::vector<ReferenceRow>& reference_rows,
                   const std::string& command_line) {
    std::error_code error_code;
    std::filesystem::create_directories(result.config.output_dir, error_code);
    if (error_code) return false;
    const auto out_dir = result.config.output_dir;

    Csv layers(out_dir / "layer_diagnostics.csv", {
        "layer_id", "total_groups", "accepted_unique_points", "invalid_points",
        "out_of_range_points", "duplicate_reports_excluded", "zero_value_points",
        "all_zero_layer", "area_weight_total", "min_repeat_count", "max_repeat_count",
        "quantile_probability", "quantile",
        "interval_lower", "interval_upper", "interval_available", "interval_status",
        "interval_method", "repeat40_quantile", "repeat400_quantile",
        "repeat_relative_change", "stability_limit", "stability_ok",
        "repeat40_interval_lower", "repeat40_interval_upper",
        "repeat400_interval_lower", "repeat400_interval_upper",
        "repeat_intervals_overlap", "reference_available", "reference_layer_id",
        "reference_repeat_count", "reference_quantile", "reference_lower",
        "reference_upper", "coverage_evaluated", "reference_covered",
        "coverage_status", "coverage_consistent", "verdict", "verdict_zh",
        "basis_category", "suggested_sample_count", "suggested_additional_samples",
        "composition_weight", "normalized_composition_weight", "contribution_to_overall", "notes"
    });
    for (const auto& layer : result.layers) {
        layers.write({
            layer.layer_id, integer(layer.total_groups), integer(layer.accepted_points),
            integer(layer.invalid_points), integer(layer.out_of_range_points),
            integer(layer.duplicate_reports), integer(layer.zero_points), yes_no(layer.all_zero_layer),
            number(layer.area_weight_total), integer(static_cast<std::size_t>(std::max<std::int64_t>(0, layer.min_repeat_count))),
            integer(static_cast<std::size_t>(std::max<std::int64_t>(0, layer.max_repeat_count))),
            number(result.selected_probability), number(layer.quantile),
            number(layer.interval.lower), number(layer.interval.upper), yes_no(layer.interval.available),
            layer.interval.status, layer.interval.method, number(layer.repeat40_quantile),
            number(layer.repeat400_quantile), number(layer.repeat_relative_change),
            number(layer.stability_limit), yes_no(layer.stability_ok),
            number(layer.repeat40_interval.lower), number(layer.repeat40_interval.upper),
            number(layer.repeat400_interval.lower), number(layer.repeat400_interval.upper),
            yes_no(layer.repeat_intervals_overlap), yes_no(layer.reference_available),
            layer.reference_layer_id, integer(static_cast<std::size_t>(std::max<std::int64_t>(0, layer.reference_repeat_count))),
            number(layer.reference_quantile), number(layer.reference_lower), number(layer.reference_upper),
            yes_no(layer.coverage_evaluated), yes_no(layer.reference_covered), layer.coverage_status,
            yes_no(layer.coverage_consistent), layer.verdict, layer.verdict_zh, layer.basis_category,
            integer(layer.suggested_sample_count), integer(layer.suggested_additional_samples),
            number(layer.composition_weight), number(layer.normalized_composition_weight),
            number(layer.contribution_to_overall), layer.notes
        });
    }

    Csv dispositions(out_dir / "sample_dispositions.csv", {
        "sample_id", "layer_id", "source_file", "source_line", "report_count_total",
        "duplicate_reports_excluded", "duplicate_conflict", "area_weight", "repeat_count",
        "organic_carbon", "zero_value", "out_of_range", "disposition", "disposition_zh",
        "used_in_layer_estimate", "used_in_overall_estimate", "silent", "notes"
    });
    for (const auto& group : result.groups) {
        std::string notes = group.invalid_reason;
        if (group.chosen.missing_weight) notes += (notes.empty() ? "" : "|") + std::string("area_weight_defaulted_to_1");
        if (group.chosen.negative_weight_repaired) notes += (notes.empty() ? "" : "|") + std::string("nonpositive_area_weight_repaired_to_1");
        if (group.chosen.missing_repeat) notes += (notes.empty() ? "" : "|") + std::string("repeat_count_defaulted_to_1");
        if (group.duplicate_conflict) notes += (notes.empty() ? "" : "|") + std::string("duplicate_reports_conflict_resolved_by_quality_rank");
        const bool used_overall = group.accepted;
        dispositions.write({
            group.chosen.sample_id, group.chosen.layer_id, group.chosen.source_file,
            integer(group.chosen.source_line), integer(group.report_count),
            integer(group.duplicate_reports), yes_no(group.duplicate_conflict),
            number(group.chosen.area_weight), integer(static_cast<std::size_t>(std::max<std::int64_t>(0, group.chosen.repeat_count))),
            number(group.chosen.value), yes_no(group.zero_value), yes_no(group.out_of_range),
            disposition_code(group.disposition), disposition_zh(group.disposition),
            yes_no(group.accepted), yes_no(used_overall), "false", notes
        });
    }

    Csv row_dispositions(out_dir / "row_dispositions.csv", {
        "source_file", "source_line", "sample_id", "layer_id", "representative",
        "disposition", "disposition_zh", "used_in_estimate", "silent"
    });
    for (const auto& group : result.groups) {
        for (const auto& report_ref : group.reports) {
            const bool representative = report_ref.source_file == group.chosen.source_file &&
                                        report_ref.source_line == group.chosen.source_line;
            const Disposition disposition = representative ? group.disposition
                                                           : Disposition::DuplicateReportExcluded;
            const bool used = representative && group.accepted;
            row_dispositions.write({
                report_ref.source_file, integer(report_ref.source_line),
                report_ref.sample_id.empty() ? group.chosen.sample_id : report_ref.sample_id,
                report_ref.layer_id, yes_no(representative), disposition_code(disposition),
                disposition_zh(disposition), yes_no(used), "false"
            });
        }
    }

    Csv anomaly_csv(out_dir / "anomaly_dispositions.csv", {
        "layer_id", "out_of_range_unique_points", "out_of_range_reports",
        "out_of_range_sample_ids", "invalid_points", "zero_value_points", "all_zero_layer",
        "zero_layer_disposition", "anomaly_disposition", "disposition_missing",
        "overall_upper_quantile_before_exclusion", "overall_upper_quantile_after_exclusion",
        "overall_relative_change", "composed_upper_quantile_before_exclusion",
        "composed_upper_quantile_after_exclusion", "composed_relative_change"
    });
    for (const auto& layer : result.layers) {
        const std::string zero_disposition = layer.all_zero_layer
            ? "valid_zero_measurements_included;zero_layer_interval_degenerate"
            : "not_applicable";
        const std::string anomaly_disposition = layer.out_of_range_points > 0
            ? "out_of_range_excluded_with_explicit_sample_identity"
            : "no_out_of_range_sample";
        anomaly_csv.write({
            layer.layer_id, integer(layer.out_of_range_points),
            integer(layer.out_of_range_points), join(out_of_range_ids(result, layer.layer_id), "|"),
            integer(layer.invalid_points), integer(layer.zero_points), yes_no(layer.all_zero_layer),
            zero_disposition, anomaly_disposition, "false", "NA", "NA", "NA", "NA", "NA", "NA"
        });
    }
    anomaly_csv.write({
        "__overall__", integer(result.anomaly_out_of_range_unique_points),
        integer(result.anomaly_out_of_range_reports), "", integer(result.invalid_points),
        integer(result.included_zero_points), "false", "aggregate", "aggregate", "false",
        number(result.anomaly_overall_before), number(result.anomaly_overall_after),
        number(result.anomaly_relative_change), number(result.anomaly_composed_before),
        number(result.anomaly_composed_after), number(result.anomaly_composed_relative_change)
    });

    Csv stability(out_dir / "repeat_stability.csv", {
        "layer_id", "unique_sample_points", "quantile_40", "quantile_400",
        "relative_change", "stability_limit", "stability_ok", "interval_40_lower",
        "interval_40_upper", "interval_400_lower", "interval_400_upper",
        "intervals_overlap", "intervals_disjoint", "reference_quantile_40",
        "reference_quantile_400", "reference_interval_overlap"
    });
    for (const auto& layer : result.layers) {
        double q40_ref = kNaN;
        double q400_ref = kNaN;
        bool ref_overlap = false;
        for (const auto& row : reference_rows) {
            if (trim(row.layer_id) != layer.layer_id) continue;
            if (std::abs(row.probability - result.selected_probability) > 1e-9 &&
                std::isfinite(row.probability)) continue;
            if (row.repeat_count == 40) q40_ref = row.quantile;
            if (row.repeat_count == 400) q400_ref = row.quantile;
        }
        if (std::isfinite(q40_ref) && std::isfinite(q400_ref) &&
            layer.repeat40_interval.available && layer.repeat400_interval.available) {
            ref_overlap = std::max(layer.repeat40_interval.lower, layer.repeat400_interval.lower) <=
                          std::min(layer.repeat40_interval.upper, layer.repeat400_interval.upper);
        }
        stability.write({
            layer.layer_id, integer(layer.accepted_points), number(layer.repeat40_quantile),
            number(layer.repeat400_quantile), number(layer.repeat_relative_change),
            number(layer.stability_limit), yes_no(layer.stability_ok),
            number(layer.repeat40_interval.lower), number(layer.repeat40_interval.upper),
            number(layer.repeat400_interval.lower), number(layer.repeat400_interval.upper),
            yes_no(layer.repeat_intervals_overlap), yes_no(layer.repeat_intervals_disjoint),
            number(q40_ref), number(q400_ref), yes_no(ref_overlap)
        });
    }

    Csv comparison(out_dir / "reference_comparison.csv", {
        "source_file", "source_line", "repeat_count", "layer_id", "probability",
        "reference_quantile", "reference_lower", "reference_upper", "reference_covered_flag",
        "our_quantile", "our_interval_lower", "our_interval_upper", "our_interval_available",
        "our_interval_covers_reference", "reference_interval_covers_our_estimate",
        "interval_overlap", "coverage_decision_consistent", "estimate_relative_difference",
        "sample_support", "evaluation_status"
    });
    for (const auto& row : reference_rows) {
        const auto found = std::find_if(result.layers.begin(), result.layers.end(), [&](const LayerResult& layer) {
            return trim(layer.layer_id) == trim(row.layer_id);
        });
        if (found == result.layers.end()) {
            comparison.write({row.source_file, integer(row.source_line), integer(static_cast<std::size_t>(std::max<std::int64_t>(0, row.repeat_count))),
                              row.layer_id, number(row.probability), number(row.quantile), number(row.lower),
                              number(row.upper), row.has_covered_flag ? yes_no(row.covered_flag) : "NA",
                              "NA", "NA", "NA", "false", "false", "false", "false", "true", "NA",
                              "0", "layer_not_found"});
            continue;
        }
        const bool same_probability = !std::isfinite(row.probability) ||
                                      std::abs(row.probability - result.selected_probability) <= 1e-9;
        const bool covers = found->interval.available && std::isfinite(row.quantile) &&
                            found->interval.lower <= row.quantile + 1e-12 &&
                            row.quantile <= found->interval.upper + 1e-12;
        const bool ref_covers = std::isfinite(row.lower) && std::isfinite(row.upper) &&
                                row.lower <= found->quantile + 1e-12 &&
                                found->quantile <= row.upper + 1e-12;
        const bool overlap = found->interval.available && std::isfinite(row.lower) && std::isfinite(row.upper) &&
                             std::max(found->interval.lower, row.lower) <=
                                 std::min(found->interval.upper, row.upper) + 1e-12;
        const bool consistent = !row.has_covered_flag || !same_probability || covers == row.covered_flag;
        const double relative = (std::isfinite(row.quantile) && found->quantile_available)
                                    ? std::abs(found->quantile - row.quantile) /
                                          std::max(1e-12, std::abs(row.quantile))
                                    : kNaN;
        comparison.write({row.source_file, integer(row.source_line), integer(static_cast<std::size_t>(std::max<std::int64_t>(0, row.repeat_count))),
                          row.layer_id, number(row.probability), number(row.quantile), number(row.lower),
                          number(row.upper), row.has_covered_flag ? yes_no(row.covered_flag) : "NA",
                          number(found->quantile), number(found->interval.lower), number(found->interval.upper),
                          yes_no(found->interval.available), yes_no(covers), yes_no(ref_covers), yes_no(overlap),
                          yes_no(consistent), number(relative), integer(found->accepted_points),
                          same_probability ? "evaluated" : "probability_mismatch"});
    }

    Csv attribution(out_dir / "attribution.csv", {
        "layer_id", "sample_points", "area_weight_total", "normalized_area_weight",
        "layer_quantile", "contribution_to_overall", "quantile_available", "interval_available",
        "included_in_overall", "ownership_note"
    });
    for (const auto& layer : result.layers) {
        std::string note;
        if (layer.accepted_points == 1) {
            note = "single_sample_layer_estimate_used_in_overall;interval_unavailable";
        } else if (layer.accepted_points > 0 && layer.min_repeat_count == 1 && layer.max_repeat_count == 1) {
            note = "all_points_have_one_measurement;estimate_used_in_overall;repeat_support_not_inflated";
        } else if (layer.all_zero_layer) {
            note = "all_zero_layer_estimate_used_in_overall;zero_measurements_participate";
        } else if (layer.out_of_range_points > 0) {
            note = "out_of_range_samples_excluded;remaining_points_used_in_overall";
        } else if (!layer.quantile_available) {
            note = "no_estimate;excluded_from_overall_composition";
        } else {
            note = "estimate_used_in_overall_composition";
        }
        attribution.write({
            layer.layer_id, integer(layer.accepted_points), number(layer.area_weight_total),
            number(layer.normalized_composition_weight), number(layer.quantile),
            number(layer.contribution_to_overall), yes_no(layer.quantile_available),
            yes_no(layer.interval.available), yes_no(layer.quantile_available && layer.area_weight_total > 0.0), note
        });
    }

    Csv quantiles(out_dir / "quantiles.csv", {
        "layer_id", "probability", "quantile", "weight_mode", "sample_support", "note"
    });
    const std::vector<double> supplemental = {0.05, 0.10, 0.25, 0.50, 0.75, 0.90, 0.95, 0.975, 0.99};
    for (const auto& layer : result.layers) {
        const auto points = accepted_points(result, layer.layer_id);
        for (double p : supplemental) {
            if (points.empty()) {
                quantiles.write({layer.layer_id, number(p), "NA", weight_mode_name(result.selected_mode),
                                 "0", "no_valid_samples"});
                continue;
            }
            std::vector<std::pair<double, double>> weighted;
            for (const auto& point : points) weighted.emplace_back(point.value, point_weight(point, result.selected_mode));
            quantiles.write({layer.layer_id, number(p), number(weighted_quantile(std::move(weighted), p)),
                             weight_mode_name(result.selected_mode), integer(points.size()), ""});
        }
    }
    // Overall composition at each probability, for auditing cross-layer
    // consistency without changing the official business quantile.
    for (double p : supplemental) {
        double total = 0.0;
        double sum = 0.0;
        bool any = false;
        for (const auto& layer : result.layers) {
            const auto points = accepted_points(result, layer.layer_id);
            if (points.empty() || layer.area_weight_total <= 0.0) continue;
            std::vector<std::pair<double, double>> weighted;
            for (const auto& point : points) weighted.emplace_back(point.value, point_weight(point, result.selected_mode));
            const double q = weighted_quantile(std::move(weighted), p);
            if (!std::isfinite(q)) continue;
            total += layer.area_weight_total;
            sum += layer.area_weight_total * q;
            any = true;
        }
        quantiles.write({"__overall__", number(p), any ? number(sum / total) : "NA",
                         weight_mode_name(result.selected_mode), integer(result.accepted_points),
                         "area_weighted_composition_of_layer_quantiles"});
    }

    Csv resample(out_dir / "resample_list.csv", {
        "layer_id", "basis_category", "verdict", "verdict_zh", "current_unique_points",
        "suggested_sample_count", "suggested_additional_samples", "reference_quantile",
        "our_interval_lower", "our_interval_upper", "coverage_status", "rationale"
    });
    std::size_t resample_count = 0;
    for (const auto& layer : result.layers) {
        const bool undercovered = layer_undercovered(layer);
        const bool listable = undercovered || layer.verdict != "continue";
        if (!listable) continue;
        ++resample_count;
        std::string rationale;
        if (layer.basis_category == "single_sample_interval_unavailable") {
            rationale = "only one unique sample; interval is explicitly unavailable and cannot support accounting";
        } else if (layer.basis_category == "all_zero_layer_coverage_shortfall") {
            rationale = "all measurements are zero and the reference quantile is outside the degenerate interval";
        } else if (layer.basis_category == "no_valid_samples_after_exclusions") {
            rationale = "all reported samples are invalid or outside the configured range";
        } else if (layer.basis_category == "post_exclusion_coverage_shortfall") {
            rationale = "after explicit out-of-range exclusions the remaining interval misses the reference fact";
        } else if (layer.basis_category == "coverage_shortfall") {
            rationale = "the layer interval does not cover the business reference quantile";
        } else {
            rationale = "sampling support cannot produce an accounting-grade interval";
        }
        resample.write({
            layer.layer_id, layer.basis_category, layer.verdict, layer.verdict_zh,
            integer(layer.accepted_points), integer(layer.suggested_sample_count),
            integer(layer.suggested_additional_samples), number(layer.reference_quantile),
            number(layer.interval.lower), number(layer.interval.upper), layer.coverage_status, rationale
        });
    }

    // Summary JSON -----------------------------------------------------------------
    Json summary = Json::object();
    summary.set("schema_version", jint(1));
    summary.set("status", jstr(result.coverage_floor_met && result.repeat_stability_ok &&
                               result.disposition_reconciled && result.overall_composition_ok
                                   ? "pass" : "attention_required"));
    summary.set("command_line", jstr(command_line));
    summary.set("input", jstr(result.input_summary));
    summary.set("quantile_probability", jnum(result.selected_probability));
    summary.set("confidence", jnum(result.config.confidence));
    summary.set("weight_mode", jstr(weight_mode_name(result.selected_mode)));
    summary.set("layer_count", jint(result.layers.size()));

    Json disposition = Json::object();
    disposition.set("rows_read", jint(result.rows_read));
    disposition.set("unique_sample_groups", jint(result.unique_sample_groups));
    disposition.set("accepted_unique_points", jint(result.accepted_points));
    disposition.set("included_zero_value_points", jint(result.included_zero_points));
    disposition.set("invalid_points_excluded", jint(result.invalid_points));
    disposition.set("out_of_range_points_excluded", jint(result.out_of_range_points));
    disposition.set("duplicate_reports_excluded", jint(result.duplicate_reports_excluded));
    disposition.set("category_reconciliation", jint(result.category_reconciliation));
    disposition.set("reconciled", jbool(result.disposition_reconciled));
    disposition.set("silently_included_or_dropped", jint(result.silently_included_or_dropped));
    summary.set("sample_dispositions", disposition);

    Json overall = Json::object();
    overall.set("quantile", jnum(result.overall_quantile));
    overall.set("quantile_available", jbool(result.overall_quantile_available));
    overall.set("interval_lower", jnum(result.overall_interval.lower));
    overall.set("interval_upper", jnum(result.overall_interval.upper));
    overall.set("interval_available", jbool(result.overall_interval.available));
    overall.set("interval_method", jstr(result.overall_interval.method));
    overall.set("pooled_quantile_supplemental", jnum(result.overall_pooled_quantile));
    overall.set("composition_relative_deviation", jnum(result.overall_composition_relative_deviation));
    overall.set("composition_limit", jnum(result.config.composition_limit));
    overall.set("composition_ok", jbool(result.overall_composition_ok));
    Json attribution_overflow = Json::array();
    for (const auto& layer : result.layers) {
        Json item = Json::object();
        item.set("layer_id", jstr(layer.layer_id));
        item.set("area_weight", jnum(layer.area_weight_total));
        item.set("normalized_weight", jnum(layer.normalized_composition_weight));
        item.set("layer_quantile", jnum(layer.quantile));
        item.set("contribution", jnum(layer.contribution_to_overall));
        item.set("included", jbool(layer.quantile_available && layer.area_weight_total > 0.0));
        attribution_overflow.push(std::move(item));
    }
    overall.set("attribution", std::move(attribution_overflow));
    overall.set("reference_available", jbool(result.overall_reference_available));
    overall.set("reference_quantile", jnum(result.overall_reference_quantile));
    overall.set("reference_covered", jbool(result.overall_reference_covered));
    summary.set("overall", std::move(overall));

    Json stability_summary = Json::object();
    stability_summary.set("repeat_40", jnum(result.repeat40_run.overall_quantile));
    stability_summary.set("repeat_400", jnum(result.repeat400_run.overall_quantile));
    double overall_repeat_change = std::abs(result.repeat400_run.overall_quantile -
                                            result.repeat40_run.overall_quantile) /
                                   std::max(1e-12, std::abs(result.repeat40_run.overall_quantile));
    stability_summary.set("overall_relative_change", jnum(overall_repeat_change));
    stability_summary.set("stability_violation_layers", jint(result.stability_violation_layers));
    stability_summary.set("repeat_interval_disjoint_layers", jint(result.repeat_interval_disjoint_layers));
    stability_summary.set("high_support_threshold", jint(result.config.high_n_support));
    stability_summary.set("high_support_limit", jnum(result.config.min_stability_high_n));
    stability_summary.set("low_support_limit", jnum(result.config.min_stability_low_n));
    stability_summary.set("ok", jbool(result.repeat_stability_ok));
    summary.set("repeat_stability", std::move(stability_summary));

    Json coverage = Json::object();
    coverage.set("referenced_layers", jint(result.referenced_layers));
    coverage.set("evaluated_layers", jint(result.coverage_evaluated_layers));
    coverage.set("interval_evaluable_layers", jint(result.coverage_interval_evaluable_layers));
    coverage.set("unavailable_reference_layers", jint(result.coverage_unavailable_layers));
    coverage.set("covered_layers", jint(result.covered_layers));
    coverage.set("uncovered_layers", jint(result.uncovered_layers));
    coverage.set("coverage_rate", jnum(result.coverage_rate));
    coverage.set("coverage_rate_all_referenced", jnum(result.coverage_rate_all_referenced));
    coverage.set("coverage_percent", jnum(result.coverage_rate * 100.0));
    coverage.set("floor", jnum(result.config.coverage_floor));
    coverage.set("floor_met", jbool(result.coverage_floor_met));
    coverage.set("coverage_drop_pp", jnum(result.coverage_drop_pp));
    coverage.set("coverage_drop_limit_pp", jnum(result.config.coverage_drop_limit_pp));
    coverage.set("coverage_drop_ok", jbool(result.coverage_drop_ok));
    coverage.set("decision_mismatch_layers", jint(result.coverage_decision_mismatch_layers));
    coverage.set("reported_interval_rate", jnum(result.coverage_evaluated_layers > 0
        ? static_cast<double>(result.coverage_interval_evaluable_layers) /
              static_cast<double>(result.coverage_evaluated_layers) : 0.0));
    summary.set("coverage", std::move(coverage));

    Json anomaly_json = Json::object();
    anomaly_json.set("out_of_range_unique_points", jint(result.anomaly_out_of_range_unique_points));
    anomaly_json.set("out_of_range_reports", jint(result.anomaly_out_of_range_reports));
    anomaly_json.set("all_zero_layers", jint(result.anomaly_all_zero_layers));
    anomaly_json.set("overall_upper_quantile_before_exclusion", jnum(result.anomaly_overall_before));
    anomaly_json.set("overall_upper_quantile_after_exclusion", jnum(result.anomaly_overall_after));
    anomaly_json.set("overall_relative_change", jnum(result.anomaly_relative_change));
    anomaly_json.set("overall_relative_change_percent", jnum(result.anomaly_relative_change * 100.0));
    anomaly_json.set("composed_upper_quantile_before_exclusion", jnum(result.anomaly_composed_before));
    anomaly_json.set("composed_upper_quantile_after_exclusion", jnum(result.anomaly_composed_after));
    anomaly_json.set("composed_relative_change", jnum(result.anomaly_composed_relative_change));
    anomaly_json.set("composed_relative_change_percent", jnum(result.anomaly_composed_relative_change * 100.0));
    anomaly_json.set("sensitivity_reported", jbool(result.anomaly_sensitivity_reported));
    anomaly_json.set("silently_excluded_samples", jint(result.silently_included_or_dropped));
    anomaly_json.set("disposition_missing_layers", jint(result.anomaly_disposition_missing_layers));
    summary.set("anomaly_sensitivity", std::move(anomaly_json));

    Json resample_summary = Json::object();
    resample_summary.set("count", jint(resample_count));
    resample_summary.set("matches_undercoverage_set", jbool(result.resample_list_matches_undercoverage));
    resample_summary.set("unavailable_single_sample_layers", jint(result.unavailable_single_sample_layers));
    resample_summary.set("zero_layer_disposition_missing", jint(result.zero_layer_disposition_missing));
    Json resample_layers = Json::array();
    for (const auto& layer : result.layers) {
        if (!(layer_undercovered(layer) || layer.verdict != "continue")) continue;
        Json item = Json::object();
        item.set("layer_id", jstr(layer.layer_id));
        item.set("basis_category", jstr(layer.basis_category));
        item.set("verdict", jstr(layer.verdict));
        item.set("verdict_zh", jstr(layer.verdict_zh));
        item.set("suggested_sample_count", jint(layer.suggested_sample_count));
        item.set("suggested_additional_samples", jint(layer.suggested_additional_samples));
        resample_layers.push(std::move(item));
    }
    resample_summary.set("layers", std::move(resample_layers));
    summary.set("resample", std::move(resample_summary));

    Json decision = Json::object();
    decision.set("code", jstr(result.accounting_decision));
    decision.set("code_zh", jstr(result.accounting_decision_zh));
    decision.set("based_on_coverage", jbool(result.coverage_floor_met));
    decision.set("based_on_repeat_stability", jbool(result.repeat_stability_ok));
    decision.set("based_on_composition", jbool(result.overall_composition_ok));
    decision.set("resample_or_unusable_layers", jint(resample_count));
    summary.set("accounting_decision", std::move(decision));

    Json resource = Json::object();
    resource.set("elapsed_seconds", jnum(result.elapsed_seconds));
    resource.set("peak_rss_kib", jint(static_cast<std::size_t>(std::max<long>(0, result.peak_rss_kib))));
    resource.set("peak_rss_mib", jnum(static_cast<double>(result.peak_rss_kib) / 1024.0));
    resource.set("combo_a_ok", jbool(result.resource_combo_a));
    resource.set("combo_a_time_limit_seconds", jnum(result.config.time_limit_a_s));
    resource.set("combo_a_rss_limit_mib", jnum(result.config.rss_limit_a_mib));
    resource.set("combo_b_ok", jbool(result.resource_combo_b));
    resource.set("combo_b_time_limit_seconds", jnum(result.config.time_limit_b_s));
    resource.set("combo_b_rss_limit_mib", jnum(result.config.rss_limit_b_mib));
    resource.set("tight_time_threshold_seconds", jnum(result.config.tight_time_threshold_s));
    resource.set("tight_rss_limit_mib", jnum(result.config.tight_rss_limit_mib));
    resource.set("tight_condition_ok", jbool(result.tight_resource_condition));
    resource.set("repeat_time_ratio", jnum(result.repeat_time_ratio));
    resource.set("repeat_rss_ratio", jnum(result.repeat_rss_ratio));
    resource.set("repeat_ratios_ok", jbool(result.repeat_resource_ratios_ok));
    summary.set("resource", std::move(resource));

    Json gates = Json::object();
    gates.set("dispositions_complete", jbool(result.disposition_reconciled &&
                                             result.silently_included_or_dropped == 0));
    gates.set("coverage_floor_met", jbool(result.coverage_floor_met));
    gates.set("coverage_drop_ok", jbool(result.coverage_drop_ok));
    gates.set("repeat_stability_ok", jbool(result.repeat_stability_ok));
    gates.set("composition_ok", jbool(result.overall_composition_ok));
    gates.set("composition_over_limit_combinations", jint(result.composition_over_limit_combinations));
    gates.set("single_sample_conclusions_complete", jbool(result.unavailable_single_sample_layers ==
        static_cast<std::size_t>(std::count_if(result.layers.begin(), result.layers.end(), [](const LayerResult& layer) {
            return layer.accepted_points == 1;
        }))));
    gates.set("resample_list_exact", jbool(result.resample_list_matches_undercoverage));
    gates.set("resource_combo_a_or_b", jbool(result.resource_combo_a || result.resource_combo_b));
    gates.set("tight_condition_ok", jbool(result.tight_resource_condition));
    summary.set("gate_checks", std::move(gates));

    Json layers_json = Json::array();
    for (const auto& layer : result.layers) {
        Json item = Json::object();
        item.set("layer_id", jstr(layer.layer_id));
        item.set("sample_support", jint(layer.accepted_points));
        item.set("quantile", jnum(layer.quantile));
        item.set("interval_lower", jnum(layer.interval.lower));
        item.set("interval_upper", jnum(layer.interval.upper));
        item.set("interval_available", jbool(layer.interval.available));
        item.set("interval_status", jstr(layer.interval.status));
        item.set("coverage_status", jstr(layer.coverage_status));
        item.set("verdict", jstr(layer.verdict));
        item.set("verdict_zh", jstr(layer.verdict_zh));
        item.set("basis_category", jstr(layer.basis_category));
        item.set("suggested_sample_count", jint(layer.suggested_sample_count));
        layers_json.push(std::move(item));
    }
    summary.set("layers", std::move(layers_json));

    Json warnings = Json::array();
    for (const auto& warning : result.warnings) warnings.push(jstr(warning));
    summary.set("warnings", std::move(warnings));

    {
        std::ofstream out(out_dir / "summary.json");
        if (!out) return false;
        out << summary.dump(2) << '\n';
    }
    {
        std::ofstream out(out_dir / "overall.json");
        if (!out) return false;
        out << summary.find("overall")->dump(2) << '\n';
    }
    {
        Json manifest = Json::object();
        manifest.set("schema_version", jint(1));
        manifest.set("command_line", jstr(command_line));
        manifest.set("quantile_probability", jnum(result.selected_probability));
        manifest.set("weight_mode", jstr(weight_mode_name(result.selected_mode)));
        Json outputs = Json::array();
        for (const char* name : {"layer_diagnostics.csv", "sample_dispositions.csv", "row_dispositions.csv",
                                 "anomaly_dispositions.csv", "repeat_stability.csv",
                                 "reference_comparison.csv", "attribution.csv", "quantiles.csv",
                                 "resample_list.csv", "overall.json", "summary.json"}) {
            outputs.push(jstr(name));
        }
        manifest.set("outputs", std::move(outputs));
        std::ofstream out(out_dir / "run_manifest.json");
        if (!out) return false;
        out << manifest.dump(2) << '\n';
    }
    return layers.ok() && dispositions.ok() && row_dispositions.ok() && anomaly_csv.ok() && stability.ok() &&
           comparison.ok() && attribution.ok() && quantiles.ok() && resample.ok();
}

}  // namespace soil
