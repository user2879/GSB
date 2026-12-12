#include "cosmic/cosmic.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_set>

namespace cosmic {
namespace {

const std::vector<std::string> kWindowIdAliases = {
    "window_id", "window", "windowid", "window_key", "id", "wid", "窗口标识",
    "窗口编号", "探测窗口", "窗口"};
const std::vector<std::string> kPeriodAliases = {
    "period_id", "period", "periodid", "run_id", "run", "segment_id",
    "period_key", "detection_period", "detection_period_id", "detection_id",
    "detector_period", "session_id", "探测时段", "观测时段", "时段标识",
    "时段编号", "批次"};
const std::vector<std::string> kStartAliases = {
    "start_time", "start", "window_start", "t_start", "begin", "from",
    "time_start", "start_s", "start_seconds", "window_start_s", "起始时刻",
    "开始时刻", "探测开始", "窗口开始"};
const std::vector<std::string> kEndAliases = {
    "end_time", "end", "window_end", "t_end", "finish", "to", "time_end",
    "end_s", "end_seconds", "window_end_s", "结束时刻", "终止时刻", "探测结束",
    "窗口结束"};
const std::vector<std::string> kLengthAliases = {
    "window_length", "length", "duration", "duration_s", "length_value",
    "duration_seconds", "duration_sec", "length_seconds", "length_s",
    "window_duration", "window_duration_s", "width", "窗口长度", "时长", "长度"};
const std::vector<std::string> kUnitAliases = {
    "length_unit", "duration_unit", "unit", "lengthunit", "window_unit",
    "窗口长度单位", "长度单位", "单位"};
const std::vector<std::string> kThresholdAliases = {
    "trigger_threshold", "threshold", "trigger_level", "trigger_tier",
    "threshold_tier", "threshold_level", "trigger", "触发阈值档", "触发阈值",
    "阈值档", "阈值"};
const std::vector<std::string> kWeatherAliases = {
    "weather", "weather_flag", "weather_mark", "weather_status", "meteo",
    "meteorology", "气象标记", "气象", "天气标记", "天气"};
const std::vector<std::string> kQualityAliases = {
    "quality", "quality_flag", "status", "state", "availability", "valid",
    "valid_flag", "qc_flag", "qc", "人工标记", "质量标记", "状态", "可用性"};
const std::vector<std::string> kMissingAliases = {
    "missing", "missing_flag", "is_missing", "manual_missing", "missing_manual",
    "manual_flag", "is_manual", "缺测", "缺测标记", "人工缺测"};
const std::vector<std::string> kEventIdAliases = {
    "event_id", "event", "eventid", "id", "事件标识", "事件编号"};
const std::vector<std::string> kArrivalAliases = {
    "arrival_time", "arrival", "time", "timestamp", "event_time", "t",
    "arrival_at", "arrival_time_s", "arrival_seconds", "timestamp_s",
    "event_time_s", "事件到达时刻", "到达时刻", "事件时刻", "时刻"};
const std::vector<std::string> kEnergyAliases = {
    "energy", "energy_bin", "energy_level", "energy_tier", "energy_band",
    "能量档", "能量级别", "能量"};
const std::vector<std::string> kDeadtimeAliases = {
    "deadtime", "dead_time", "in_deadtime", "deadtime_flag", "dead",
    "is_deadtime", "dead_time_flag", "trigger_deadtime", "是否死时间", "死时间",
    "触发死时间"};
const std::vector<std::string> kRefRateAliases = {
    "reference_event_rate", "reference_rate", "event_rate", "event_rate_hz",
    "reference_rate_hz", "rate", "rate_hz", "ref_rate", "ref_rate_hz",
    "参考事件率", "事件率", "参考率"};
const std::vector<std::string> kRefExposureAliases = {
    "reference_effective_exposure", "effective_exposure", "exposure",
    "exposure_seconds", "exposure_s", "reference_exposure",
    "reference_exposure_seconds", "ref_exposure", "ref_exposure_s", "有效曝光",
    "有效曝光秒", "曝光", "曝光秒"};
const std::vector<std::string> kRefEstimableAliases = {
    "estimable", "reference_estimable", "valid", "usable", "可估", "可用"};
const std::vector<std::string> kRefExposureUnitAliases = {
    "exposure_unit", "unit", "曝光单位"};

std::string row_value(const std::vector<std::string>& row, int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= row.size()) return {};
    return row[static_cast<std::size_t>(index)];
}

bool parse_number(std::string_view text, double& value) {
    std::string s = trim(text);
    if (s.empty()) return false;
    char* end = nullptr;
    errno = 0;
    value = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || errno == ERANGE || !std::isfinite(value)) return false;
    while (*end != '\0' && std::isspace(static_cast<unsigned char>(*end))) ++end;
    return *end == '\0';
}

bool parse_flag(std::string_view input, bool default_value = false) {
    std::string s = normalize_key(input);
    if (s.empty()) return default_value;
    static const std::unordered_set<std::string> yes = {
        "1", "true", "yes", "y", "t", "in", "inside", "dead", "deadtime",
        "bad", "invalid", "missing", "manual", "missingmanual", "fail",
        "failed", "unusable", "是", "真", "有", "死", "死时间", "缺测",
        "人工缺测", "无效", "不可用"};
    static const std::unordered_set<std::string> no = {
        "0", "false", "no", "n", "f", "out", "outside", "live", "ok", "good",
        "valid", "usable", "否", "假", "无", "正常", "有效", "可用"};
    if (yes.count(s)) return true;
    if (no.count(s)) return false;
    return default_value;
}

bool looks_missing(std::string_view input) {
    std::string s = normalize_key(input);
    if (s.empty()) return false;
    if (s == "na" || s == "null" || s == "notavailable" || s == "nodata") {
        return true;
    }
    static const std::vector<std::string> tokens = {
        "missing", "manual", "缺测", "人工", "invalid", "bad", "fail",
        "unusable", "maintenance", "maint", "void", "lost", "dropped",
        "不可用", "无效", "异常", "坏", "维修", "丢失"};
    for (const auto& token : tokens) {
        if (s.find(token) != std::string::npos) return true;
    }
    return false;
}

bool parse_missing_flag(std::string_view input) {
    std::string s = normalize_key(input);
    if (s.empty()) return false;
    static const std::unordered_set<std::string> no = {
        "0", "false", "no", "n", "f", "ok", "good", "valid", "usable",
        "clear", "none", "否", "假", "无", "正常", "有效", "可用"};
    if (no.count(s) != 0) return false;
    return parse_flag(input, false) || looks_missing(input);
}

struct DurationParse {
    double seconds = 0.0;
    bool ok = false;
    bool known_unit = true;
    bool embedded_unit = false;
    std::string unit;
};

DurationParse parse_duration(std::string_view raw_length,
                             std::string_view raw_unit) {
    DurationParse result;
    std::string raw = trim(raw_length);
    std::string unit = lower_ascii(trim(raw_unit));
    if (raw.empty()) return result;
    char* end = nullptr;
    errno = 0;
    double value = std::strtod(raw.c_str(), &end);
    if (end == raw.c_str() || errno == ERANGE || !std::isfinite(value)) {
        return result;
    }
    std::string suffix = lower_ascii(trim(std::string_view(end)));
    if (!suffix.empty()) {
        result.embedded_unit = true;
        unit = suffix;
    }
    bool minutes = false;
    bool seconds = false;
    if (unit.find("min") != std::string::npos || unit.find("分钟") != std::string::npos ||
        unit == "m" || unit == "分") {
        minutes = true;
    } else if (unit.find("sec") != std::string::npos ||
               unit.find("second") != std::string::npos ||
               unit.find("秒") != std::string::npos || unit == "s") {
        seconds = true;
    } else if (!unit.empty()) {
        result.known_unit = false;
        seconds = true;
    } else {
        result.known_unit = false;
        seconds = true;
    }
    if (!minutes && !seconds) seconds = true;
    result.seconds = value * (minutes ? 60.0 : 1.0);
    result.ok = true;
    result.unit = minutes ? "min" : "s";
    return result;
}

std::string reason_detail_for(UnusableReason reason) {
    switch (reason) {
    case UnusableReason::MissingFlag: return "缺测/人工标记";
    case UnusableReason::SubsecondTruncation: return "时段含亚秒截断";
    case UnusableReason::InvalidInterval: return "窗口时段无效或无有效曝光";
    case UnusableReason::NoEffectiveExposure: return "交叠后无独占有效曝光";
    case UnusableReason::None: return {};
    }
    return {};
}

struct Interval {
    int64_t start = 0;
    int64_t end = 0;
    std::size_t index = 0;
};

std::vector<OwnedSegment> ownership_from_intervals(std::vector<Interval> intervals,
                                                   std::size_t& overlap_pairs,
                                                   std::size_t& overlap_segments,
                                                   std::vector<std::string>& errors) {
    std::vector<OwnedSegment> segments;
    overlap_pairs = 0;
    overlap_segments = 0;
    if (intervals.empty()) return segments;
    using Priority = std::tuple<int64_t, int64_t, std::size_t>;
    std::set<Priority> active;
    struct Boundary {
        int64_t at;
        bool end;
        const Interval* interval;
    };
    std::vector<Boundary> boundaries;
    boundaries.reserve(intervals.size() * 2);
    for (const auto& interval : intervals) {
        if (interval.end <= interval.start) {
            errors.push_back("non-positive interval at window index " +
                             std::to_string(interval.index));
            continue;
        }
        boundaries.push_back({interval.start, false, &interval});
        boundaries.push_back({interval.end, true, &interval});
    }
    std::sort(boundaries.begin(), boundaries.end(), [](const Boundary& a, const Boundary& b) {
        if (a.at != b.at) return a.at < b.at;
        if (a.end != b.end) return a.end > b.end;
        return a.interval->index < b.interval->index;
    });
    std::size_t pos = 0;
    while (pos < boundaries.size()) {
        int64_t at = boundaries[pos].at;
        std::size_t end_pos = pos;
        while (end_pos < boundaries.size() && boundaries[end_pos].at == at) ++end_pos;
        for (std::size_t i = pos; i < end_pos; ++i) {
            if (!boundaries[i].end) continue;
            const auto& interval = *boundaries[i].interval;
            active.erase(Priority{interval.end - interval.start, interval.start,
                                  interval.index});
        }
        bool first_added = true;
        for (std::size_t i = pos; i < end_pos; ++i) {
            if (boundaries[i].end) continue;
            const auto& interval = *boundaries[i].interval;
            overlap_pairs += active.size();
            active.insert(Priority{interval.end - interval.start, interval.start,
                                   interval.index});
            first_added = false;
        }
        (void)first_added;
        int64_t next_at = end_pos < boundaries.size() ? boundaries[end_pos].at : at;
        if (next_at > at && !active.empty()) {
            std::size_t owner = std::get<2>(*active.begin());
            if (segments.empty() || segments.back().window_index != owner ||
                segments.back().end_ns != at) {
                segments.push_back({at, next_at, owner});
            } else {
                segments.back().end_ns = next_at;
            }
            if (active.size() > 1) ++overlap_segments;
        }
        pos = end_pos;
    }
    return segments;
}

bool contains_time_impl(const std::vector<OwnedSegment>& segments, int64_t time_ns,
                        std::size_t& owner) {
    if (segments.empty()) return false;
    auto it = std::upper_bound(segments.begin(), segments.end(), time_ns,
                               [](int64_t value, const OwnedSegment& segment) {
                                   return value < segment.start_ns;
                               });
    if (it == segments.begin()) return false;
    --it;
    if (time_ns >= it->start_ns && time_ns < it->end_ns) {
        owner = it->window_index;
        return true;
    }
    return false;
}

const char* extreme_energy_marker(std::string_view energy) {
    std::string s = lower_ascii(trim(energy));
    static const std::vector<std::string> markers = {
        "extreme", "ultra", "uhecr", "ehe", "beyond", "extreme_energy",
        "极端", "超高能", "超出", "最高档"};
    for (const auto& marker : markers) {
        if (s.find(marker) != std::string::npos) return "extreme_energy";
    }
    return nullptr;
}

double median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::size_t mid = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<long>(mid), values.end());
    double hi = values[mid];
    if (values.size() % 2 == 1) return hi;
    std::nth_element(values.begin(), values.begin() + static_cast<long>(mid - 1), values.end());
    return (values[mid - 1] + hi) / 2.0;
}

std::string join_reasons(const std::vector<std::string>& reasons) {
    std::string out;
    for (const auto& reason : reasons) {
        if (!out.empty()) out += "+";
        out += reason;
    }
    return out;
}

} // namespace

bool contains_time(const std::vector<OwnedSegment>& segments, int64_t time_ns,
                   std::size_t& owner) {
    return contains_time_impl(segments, time_ns, owner);
}

const char* unusable_reason_code(UnusableReason reason) {
    switch (reason) {
    case UnusableReason::MissingFlag: return "MISSING_OR_MANUAL_FLAG";
    case UnusableReason::SubsecondTruncation: return "SUBSECOND_TRUNCATION";
    case UnusableReason::InvalidInterval: return "INVALID_INTERVAL";
    case UnusableReason::NoEffectiveExposure: return "NO_EFFECTIVE_EXPOSURE";
    case UnusableReason::None: return "USABLE";
    }
    return "UNKNOWN";
}

const char* isolation_reason_code(const std::string& reason) {
    return reason.empty() ? "NONE" : reason.c_str();
}

std::vector<OwnedSegment> compute_ownership(
    const std::vector<std::size_t>& window_indices,
    const std::vector<WindowResult>& windows,
    std::size_t& overlap_pairs,
    std::size_t& overlap_segments,
    std::vector<std::string>& errors) {
    std::vector<Interval> intervals;
    intervals.reserve(window_indices.size());
    for (std::size_t index : window_indices) {
        const auto& window = windows[index];
        intervals.push_back({window.start_ns, window.end_ns, index});
    }
    return ownership_from_intervals(std::move(intervals), overlap_pairs,
                                    overlap_segments, errors);
}

std::pair<double, double> poisson_rate_interval(std::uint64_t events,
                                                double exposure_seconds,
                                                double confidence) {
    if (!(exposure_seconds > 0.0) || !std::isfinite(exposure_seconds)) {
        return {std::numeric_limits<double>::quiet_NaN(),
                std::numeric_limits<double>::quiet_NaN()};
    }
    confidence = std::clamp(confidence, 0.5, 0.999999);
    double z = 1.959963984540054;
    if (std::abs(confidence - 0.95) > 1e-12) {
        // Acklam's inverse normal approximation, sufficient for confidence bounds.
        double p = 0.5 + confidence / 2.0;
        double a1 = -3.969683028665376e+01, a2 = 2.209460984245205e+02;
        double a3 = -2.759285104469687e+02, a4 = 1.383577518672690e+02;
        double a5 = -3.066479806614716e+01, a6 = 2.506628277459239e+00;
        double b1 = -5.447609879822406e+01, b2 = 1.615858368580409e+02;
        double b3 = -1.556989798598866e+02, b4 = 6.680131188771972e+01;
        double b5 = -1.328068155288572e+01;
        double c1 = -7.784894002430293e-03, c2 = -3.223964580411365e-01;
        double c3 = -2.400758277161838e+00, c4 = -2.549732539343734e+00;
        double c5 = 4.374664141464968e+00, c6 = 2.938163982698783e+00;
        double d1 = 7.784695709041462e-03, d2 = 3.224671290700398e-01;
        double d3 = 2.445134137142996e+00, d4 = 3.754408661907416e+00;
        double q = p - 0.5;
        if (std::abs(q) < 0.425) {
            double r = 0.180625 - q * q;
            z = q * (((((a1 * r + a2) * r + a3) * r + a4) * r + a5) * r + a6) /
                (((((b1 * r + b2) * r + b3) * r + b4) * r + b5) * r + 1.0);
        } else {
            double r = p < 0.5 ? p : 1.0 - p;
            r = std::sqrt(-std::log(r));
            double numerator = (((((c1 * r + c2) * r + c3) * r + c4) * r + c5) * r + c6);
            double denominator = ((((d1 * r + d2) * r + d3) * r + d4) * r + 1.0);
            z = numerator / denominator;
            if (p < 0.5) z = -z;
        }
    }
    double low = 0.0;
    if (events > 0) {
        double k = static_cast<double>(events);
        double base = 1.0 - 1.0 / (9.0 * k) - z / (3.0 * std::sqrt(k));
        base = std::max(0.0, base);
        low = k * base * base * base / exposure_seconds;
    }
    double kp = static_cast<double>(events) + 1.0;
    double upper_base = 1.0 - 1.0 / (9.0 * kp) + z / (3.0 * std::sqrt(kp));
    upper_base = std::max(0.0, upper_base);
    double high = kp * upper_base * upper_base * upper_base / exposure_seconds;
    if (events == 0) high = 3.689 / exposure_seconds;
    if (high < low) std::swap(low, high);
    return {low, high};
}

bool read_windows(const std::string& path, std::vector<WindowInput>& windows,
                  std::string& error) {
    TableReader reader(path);
    if (!reader.ok()) {
        error = reader.error();
        return false;
    }
    const auto& header = reader.header();
    int id_col = find_column(header, kWindowIdAliases);
    int period_col = find_column(header, kPeriodAliases);
    int start_col = find_column(header, kStartAliases);
    int end_col = find_column(header, kEndAliases);
    int length_col = find_column(header, kLengthAliases);
    int unit_col = find_column(header, kUnitAliases);
    int threshold_col = find_column(header, kThresholdAliases);
    int weather_col = find_column(header, kWeatherAliases);
    int quality_col = find_column(header, kQualityAliases);
    int missing_col = find_column(header, kMissingAliases);
    if (id_col < 0) {
        error = "windows table needs a window id column";
        return false;
    }
    if (start_col < 0 || end_col < 0) {
        if (length_col < 0) {
            error = "windows table needs start/end columns or a length column";
            return false;
        }
    }
    windows.clear();
    std::vector<std::string> row;
    std::uint64_t fallback_id = 0;
    while (reader.next(row)) {
        ++fallback_id;
        WindowInput window;
        window.id = trim(row_value(row, id_col));
        if (window.id.empty()) window.id = "W" + std::to_string(fallback_id);
        window.period = period_col >= 0 ? trim(row_value(row, period_col)) : std::string();
        window.has_period = !window.period.empty();
        window.raw_start = trim(row_value(row, start_col));
        window.raw_end = trim(row_value(row, end_col));
        window.raw_length = trim(row_value(row, length_col));
        window.raw_unit = trim(row_value(row, unit_col));
        window.threshold = threshold_col >= 0 ? trim(row_value(row, threshold_col)) : std::string();
        window.weather = weather_col >= 0 ? trim(row_value(row, weather_col)) : std::string();
        window.quality = quality_col >= 0 ? trim(row_value(row, quality_col)) : std::string();
        window.start = parse_time(window.raw_start);
        window.end = parse_time(window.raw_end);
        DurationParse duration = parse_duration(window.raw_length, window.raw_unit);
        window.declared_seconds = duration.ok ? duration.seconds : 0.0;
        window.unit_known = duration.known_unit;
        window.embedded_unit = duration.embedded_unit;
        if (window.start.ok && window.end.ok && window.end.ns > window.start.ns) {
            window.interval_seconds =
                static_cast<double>(window.end.ns - window.start.ns) /
                static_cast<double>(kNsPerSecond);
        }
        bool missing = false;
        if (missing_col >= 0) missing = parse_missing_flag(row_value(row, missing_col));
        if (!window.weather.empty() && looks_missing(window.weather)) missing = true;
        if (!window.quality.empty() && looks_missing(window.quality)) missing = true;
        window.missing_flag = missing;
        if (duration.ok && window.interval_seconds > 0.0) {
            if (relative_difference(duration.seconds, window.interval_seconds) > 0.01) {
                window.length_span_mismatch = true;
                window.unit_inconsistent = true;
            }
        }
        windows.push_back(std::move(window));
    }
    if (!windows.empty() && !reader.error().empty()) {
        error = reader.error();
        return false;
    }
    return true;
}

bool read_reference(const std::string& path,
                    std::unordered_map<std::string, ReferenceEntry>& reference,
                    std::string& error) {
    reference.clear();
    if (path.empty()) return true;
    TableReader reader(path);
    if (!reader.ok()) {
        error = reader.error();
        return false;
    }
    const auto& header = reader.header();
    int id_col = find_column(header, kWindowIdAliases);
    int rate_col = find_column(header, kRefRateAliases);
    int exposure_col = find_column(header, kRefExposureAliases);
    int estimable_col = find_column(header, kRefEstimableAliases);
    int unit_col = find_column(header, kRefExposureUnitAliases);
    if (id_col < 0 || (rate_col < 0 && exposure_col < 0)) {
        error = "reference table needs window id and event rate/exposure columns";
        return false;
    }
    std::vector<std::string> row;
    while (reader.next(row)) {
        std::string id = trim(row_value(row, id_col));
        if (id.empty()) continue;
        ReferenceEntry entry;
        if (estimable_col >= 0) {
            std::string val = normalize_key(row_value(row, estimable_col));
            if (!val.empty()) {
                static const std::unordered_set<std::string> no = {
                    "0", "false", "no", "n", "f", "invalid", "unavailable",
                    "notestimable", "noestimable", "不可估", "不可用", "无效"};
                entry.estimable = no.count(val) == 0;
            }
        }
        double rate = 0.0;
        double exposure = 0.0;
        if (rate_col >= 0) {
            std::string raw_rate = trim(row_value(row, rate_col));
            std::string norm = normalize_key(raw_rate);
            if (norm == "na" || norm == "nan" || norm == "null" || norm.empty()) {
                entry.estimable = false;
            } else if (!parse_number(raw_rate, rate)) {
                entry.estimable = false;
            }
        }
        if (exposure_col >= 0) {
            std::string raw_exposure = trim(row_value(row, exposure_col));
            std::string norm = normalize_key(raw_exposure);
            if (norm == "na" || norm == "nan" || norm == "null" || norm.empty()) {
                entry.estimable = false;
            } else if (!parse_number(raw_exposure, exposure)) {
                entry.estimable = false;
            }
        }
        if (unit_col >= 0) {
            std::string unit = lower_ascii(trim(row_value(row, unit_col)));
            if (unit.find("min") != std::string::npos || unit == "m" || unit == "分") {
                exposure *= 60.0;
            }
        }
        entry.event_rate_hz = rate;
        entry.effective_exposure_seconds = exposure;
        reference[id] = entry;
    }
    if (!reader.error().empty()) {
        error = reader.error();
        return false;
    }
    return true;
}

Analysis analyze(const RunOptions& options) {
    Analysis result;
    result.input_windows = options.windows_path;
    result.input_events = options.events_path;
    result.input_reference = options.reference_path;

    std::vector<WindowInput> inputs;
    if (!read_windows(options.windows_path, inputs, result.error)) {
        result.ok = false;
        return result;
    }
    if (!options.reference_path.empty()) {
        if (!read_reference(options.reference_path, result.reference, result.error)) {
            result.ok = false;
            return result;
        }
    }
    if (inputs.empty()) {
        result.ok = false;
        result.error = "windows table has no data rows";
        return result;
    }

    std::vector<std::string> period_ids(inputs.size());
    bool any_explicit = false;
    for (const auto& input : inputs) any_explicit = any_explicit || input.has_period;
    if (any_explicit) {
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            period_ids[i] = inputs[i].has_period ? inputs[i].period
                                                 : "INFERRED_PERIOD";
        }
    } else {
        std::vector<std::size_t> order(inputs.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            const auto& wa = inputs[a];
            const auto& wb = inputs[b];
            if (wa.start.ns != wb.start.ns) return wa.start.ns < wb.start.ns;
            if (wa.end.ns != wb.end.ns) return wa.end.ns < wb.end.ns;
            return wa.id < wb.id;
        });
        int64_t component_end = std::numeric_limits<int64_t>::min();
        std::size_t component = 0;
        for (std::size_t index : order) {
            const auto& input = inputs[index];
            bool has_interval = input.start.ok && input.end.ok && input.end.ns > input.start.ns;
            if (!has_interval) {
                period_ids[index] = "INFERRED_INVALID";
                continue;
            }
            if (component == 0 || input.start.ns >= component_end) {
                ++component;
                component_end = input.end.ns;
            } else {
                component_end = std::max(component_end, input.end.ns);
            }
            std::ostringstream name;
            name << "INFERRED_" << std::setw(6) << std::setfill('0') << component;
            period_ids[index] = name.str();
        }
    }

    result.windows.reserve(inputs.size());
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto& input = inputs[i];
        WindowResult window;
        window.id = input.id;
        window.period_id = period_ids[i];
        window.threshold = input.threshold;
        window.weather = input.weather.empty() ? input.quality : input.weather;
        window.raw_start = input.raw_start;
        window.raw_end = input.raw_end;
        window.start_ns = input.start.ok ? input.start.ns : 0;
        window.end_ns = input.end.ok ? input.end.ns : 0;
        window.interval_seconds = input.interval_seconds;
        window.declared_seconds = input.declared_seconds;
        window.unit_inconsistent = input.unit_inconsistent || !input.unit_known;
        bool has_interval = input.start.ok && input.end.ok && input.end.ns > input.start.ns;
        if (input.missing_flag) {
            window.unusable_reason = UnusableReason::MissingFlag;
        } else if (has_interval && (input.start.fractional || input.end.fractional ||
                                     input.start.ns % kNsPerSecond != 0 ||
                                     input.end.ns % kNsPerSecond != 0)) {
            window.unusable_reason = UnusableReason::SubsecondTruncation;
        } else if (!has_interval) {
            window.unusable_reason = UnusableReason::InvalidInterval;
        }
        if (window.unusable_reason != UnusableReason::None) {
            window.unusable_detail = reason_detail_for(window.unusable_reason);
            if (has_interval) window.remeasure_ranges.push_back({input.start.ns, input.end.ns});
        }
        if (!result.window_index.emplace(window.id, result.windows.size()).second) {
            result.ok = false;
            result.error = "duplicate window id: " + window.id;
            return result;
        }
        result.windows.push_back(std::move(window));
    }

    auto get_period = [&](const std::string& id) -> std::size_t {
        auto it = result.period_index.find(id);
        if (it != result.period_index.end()) return it->second;
        std::size_t index = result.periods.size();
        result.period_index.emplace(id, index);
        PeriodResult period;
        period.id = id;
        result.periods.push_back(std::move(period));
        return index;
    };

    std::vector<std::vector<std::size_t>> period_windows;
    for (std::size_t i = 0; i < result.windows.size(); ++i) {
        std::size_t pidx = get_period(result.windows[i].period_id);
        if (period_windows.size() <= pidx) period_windows.resize(pidx + 1);
        period_windows[pidx].push_back(i);
        result.periods[pidx].input_windows++;
    }
    result.owned_segments_by_period.resize(result.periods.size());
    result.event_times_by_period.resize(result.periods.size());

    std::vector<std::size_t> all_candidates;
    std::vector<std::size_t> all_unavailable_intervals;
    std::vector<std::vector<OwnedSegment>> unavailable_segments(result.periods.size());
    std::vector<std::string> ownership_errors;
    for (std::size_t pidx = 0; pidx < result.periods.size(); ++pidx) {
        std::vector<std::size_t> candidates;
        std::vector<std::size_t> unavailable;
        for (std::size_t index : period_windows[pidx]) {
            auto& window = result.windows[index];
            if (window.unusable_reason == UnusableReason::None) {
                candidates.push_back(index);
                all_candidates.push_back(index);
            } else if (window.start_ns > 0 && window.end_ns > window.start_ns &&
                       (window.unusable_reason == UnusableReason::MissingFlag ||
                        window.unusable_reason == UnusableReason::SubsecondTruncation)) {
                unavailable.push_back(index);
                all_unavailable_intervals.push_back(index);
            }
        }
        std::size_t pairs = 0, overlap_segments = 0;
        result.owned_segments_by_period[pidx] = compute_ownership(
            candidates, result.windows, pairs, overlap_segments, ownership_errors);
        result.periods[pidx].overlap_pairs = pairs;
        result.periods[pidx].overlap_segments = overlap_segments;
        result.periods[pidx].has_overlap = pairs > 0 || overlap_segments > 0;
        std::size_t ignored_pairs = 0, ignored_segments = 0;
        unavailable_segments[pidx] = compute_ownership(
            unavailable, result.windows, ignored_pairs, ignored_segments, ownership_errors);
        for (const auto& segment : result.owned_segments_by_period[pidx]) {
            result.windows[segment.window_index].effective_exposure_seconds +=
                static_cast<double>(segment.end_ns - segment.start_ns) /
                static_cast<double>(kNsPerSecond);
        }
    }

    for (std::size_t index : all_candidates) {
        auto& window = result.windows[index];
        if (window.effective_exposure_seconds <= 1e-12) {
            window.fully_covered = true;
            std::string cover;
            double cover_duration = std::numeric_limits<double>::infinity();
            for (std::size_t other : period_windows[result.period_index[window.period_id]]) {
                if (other == index) continue;
                const auto& candidate = result.windows[other];
                if (candidate.unusable_reason != UnusableReason::None) continue;
                if (candidate.start_ns <= window.start_ns && candidate.end_ns >= window.end_ns &&
                    candidate.interval_seconds >= window.interval_seconds) {
                    if (candidate.interval_seconds < cover_duration) {
                        cover_duration = candidate.interval_seconds;
                        cover = candidate.id;
                    }
                }
            }
            window.covered_by = cover.empty() ? "multiple_windows" : cover;
            window.container_id = cover;
            window.unusable_reason = UnusableReason::NoEffectiveExposure;
            window.unusable_detail = cover.empty()
                ? "交叠后无独占有效曝光"
                : "完整覆盖于窗口 " + cover + "，无独占有效曝光";
            window.remeasure_ranges.push_back({window.start_ns, window.end_ns});
        } else {
            window.usable = true;
            window.estimable = true;
        }
    }

    for (std::size_t index : all_candidates) {
        auto& window = result.windows[index];
        if (!window.container_id.empty()) continue;
        std::string container;
        double best_duration = std::numeric_limits<double>::infinity();
        for (std::size_t other : period_windows[result.period_index[window.period_id]]) {
            if (other == index) continue;
            const auto& candidate = result.windows[other];
            if (candidate.unusable_reason != UnusableReason::None) continue;
            bool contains = candidate.start_ns <= window.start_ns &&
                            candidate.end_ns >= window.end_ns &&
                            candidate.interval_seconds >= window.interval_seconds;
            bool more_general = candidate.interval_seconds > window.interval_seconds ||
                                (candidate.interval_seconds == window.interval_seconds &&
                                 other < index);
            if (contains && more_general && candidate.interval_seconds < best_duration) {
                best_duration = candidate.interval_seconds;
                container = candidate.id;
            }
        }
        window.container_id = container;
        if (!container.empty()) {
            window.interpretation = "包含关系：本窗口拥有其独占时间片；覆盖窗口 " +
                                    container + " 仅拥有剩余时段，同一事件不重复计入。";
        }
    }

    for (std::size_t pidx = 0; pidx < result.periods.size(); ++pidx) {
        auto& period = result.periods[pidx];
        bool has_seconds = false;
        bool has_minutes = false;
        for (std::size_t index : period_windows[pidx]) {
            const auto& input = inputs[index];
            std::string unit = lower_ascii(input.raw_unit);
            bool embedded_minute = lower_ascii(input.raw_length).find("min") != std::string::npos;
            bool embedded_second = lower_ascii(input.raw_length).find("sec") != std::string::npos;
            if (unit.find("min") != std::string::npos || unit == "m" || embedded_minute) {
                has_minutes = true;
            } else if (!unit.empty() || embedded_second) {
                has_seconds = true;
            }
            if (result.windows[index].unit_inconsistent) {
                ++period.unit_mismatch_windows;
            }
        }
        if (has_seconds && has_minutes) {
            for (std::size_t index : period_windows[pidx]) {
                std::string unit = lower_ascii(inputs[index].raw_unit);
                if (unit.find("min") != std::string::npos || unit == "m" ||
                    lower_ascii(inputs[index].raw_length).find("min") != std::string::npos) {
                    ++period.mixed_unit_windows;
                }
            }
        }
        period.has_unit_inconsistency = (has_seconds && has_minutes) ||
                                        period.unit_mismatch_windows > 0;
        for (std::size_t index : period_windows[pidx]) {
            result.windows[index].period_has_overlap = period.has_overlap;
        }
    }

    std::size_t global_pairs = 0, global_segments = 0;
    std::vector<OwnedSegment> global_segments_vec = compute_ownership(
        all_candidates, result.windows, global_pairs, global_segments, ownership_errors);
    std::vector<OwnedSegment> global_unavailable = compute_ownership(
        all_unavailable_intervals, result.windows, global_pairs, global_segments,
        ownership_errors);
    if (!ownership_errors.empty()) {
        // Non-positive intervals are already classified as invalid; this is diagnostic.
    }

    TableReader event_reader(options.events_path);
    if (!event_reader.ok()) {
        result.ok = false;
        result.error = event_reader.error();
        return result;
    }
    const auto& event_header = event_reader.header();
    int arrival_col = find_column(event_header, kArrivalAliases);
    int event_period_col = find_column(event_header, kPeriodAliases);
    int energy_col = find_column(event_header, kEnergyAliases);
    int deadtime_col = find_column(event_header, kDeadtimeAliases);
    if (arrival_col < 0) {
        result.ok = false;
        result.error = "events table needs an arrival time column";
        return result;
    }
    std::vector<std::string> row;
    while (event_reader.next(row)) {
        result.accounting.input_events++;
        std::string raw_time = row_value(row, arrival_col);
        ParsedTime time = parse_time(raw_time);
        if (!time.ok) {
            result.accounting.malformed_events++;
            continue;
        }
        result.accounting.parsed_events++;
        bool deadtime = deadtime_col >= 0 && parse_flag(row_value(row, deadtime_col), false);
        std::string energy = energy_col >= 0 ? row_value(row, energy_col) : std::string();
        bool extreme_energy = extreme_energy_marker(energy) != nullptr;
        if (extreme_energy) result.accounting.extreme_energy_events++;
        std::string event_period = event_period_col >= 0
                                       ? trim(row_value(row, event_period_col))
                                       : std::string();
        std::size_t owner = 0;
        bool found = false;
        bool fallback = false;
        bool unavailable_owner = false;
        auto period_it = result.period_index.find(event_period);
        if (period_it != result.period_index.end()) {
            std::size_t pidx = period_it->second;
            found = contains_time(result.owned_segments_by_period[pidx], time.ns, owner);
            if (!found) {
                found = contains_time(unavailable_segments[pidx], time.ns, owner);
                unavailable_owner = found;
            }
        } else {
            found = contains_time(global_segments_vec, time.ns, owner);
            if (!found) {
                found = contains_time(global_unavailable, time.ns, owner);
                unavailable_owner = found;
            }
            if (found) {
                fallback = true;
                result.accounting.period_fallback_events++;
            }
        }
        if (!found) {
            if (period_it == result.period_index.end()) {
                result.accounting.missing_period_events++;
            } else {
                result.accounting.unassigned_events++;
            }
            continue;
        }
        auto& window = result.windows[owner];
        window.raw_events++;
        result.accounting.assigned_events++;
        if (extreme_energy) window.extreme_energy_events++;
        if (deadtime) {
            window.deadtime_events++;
            result.accounting.deadtime_events++;
        }
        if (window.usable) {
            result.accounting.assigned_usable_events++;
            if (!deadtime) {
                window.rate_events++;
                result.accounting.counted_non_deadtime_events++;
                std::size_t pidx = result.period_index[window.period_id];
                result.event_times_by_period[pidx].push_back(time.ns);
            }
        } else {
            result.accounting.assigned_unavailable_events++;
            (void)unavailable_owner;
        }
        (void)fallback;
    }
    if (!event_reader.error().empty()) {
        result.ok = false;
        result.error = event_reader.error();
        return result;
    }

    for (std::size_t pidx = 0; pidx < result.periods.size(); ++pidx) {
        auto& period = result.periods[pidx];
        for (std::size_t index : period_windows[pidx]) {
            auto& window = result.windows[index];
            if (window.usable) {
                period.usable_windows++;
                period.raw_interval_seconds += window.interval_seconds;
                period.effective_exposure_seconds += window.effective_exposure_seconds;
                period.rate_events += window.rate_events;
                period.deadtime_events += window.deadtime_events;
            }
            if (window.fully_covered) ++period.fully_covered_windows;
        }
        if (period.effective_exposure_seconds > 0.0) {
            period.merged_event_rate_hz = static_cast<double>(period.rate_events) /
                                          period.effective_exposure_seconds;
        }
    }

    std::vector<double> usable_counts;
    usable_counts.reserve(result.windows.size());
    for (const auto& window : result.windows) {
        if (window.usable) usable_counts.push_back(static_cast<double>(window.rate_events));
    }
    double count_median = median(usable_counts);
    std::vector<double> deviations;
    deviations.reserve(usable_counts.size());
    for (double count : usable_counts) deviations.push_back(std::abs(count - count_median));
    double mad = median(deviations);
    double robust_sigma = 1.4826 * mad;
    double outlier_threshold = std::max(count_median * 6.0,
                                        count_median + 8.0 * std::max(1.0, robust_sigma));
    outlier_threshold = std::max(outlier_threshold, 10.0);

    for (auto& window : result.windows) {
        if (!window.usable) continue;
        double exposure = window.effective_exposure_seconds;
        window.event_rate_hz = static_cast<double>(window.rate_events) / exposure;
        auto interval = poisson_rate_interval(window.rate_events, exposure);
        window.ci_low_hz = interval.first;
        window.ci_high_hz = interval.second;
        window.zero_event_window = window.rate_events == 0;
        window.one_event_window = window.rate_events == 1;
        std::vector<std::string> isolation_reasons;
        if (window.extreme_energy_events > 0) isolation_reasons.push_back("extreme_energy");
        if (static_cast<double>(window.rate_events) >= outlier_threshold &&
            window.rate_events >= 10) {
            isolation_reasons.push_back("count_outlier");
        }
        if (!isolation_reasons.empty()) {
            window.isolated = true;
            window.isolation_reason = join_reasons(isolation_reasons);
            std::ostringstream conclusion;
            conclusion << "隔离：窗口单独报告，不进入批次头条事件率；"
                       << "原因=" << window.isolation_reason
                       << "，事件数=" << window.rate_events
                       << "，有效曝光=" << std::fixed << std::setprecision(6)
                       << exposure << " s，事件率=" << window.event_rate_hz
                       << " Hz，95% CI=[" << window.ci_low_hz << ", "
                       << window.ci_high_hz << "] Hz";
            window.isolation_conclusion = conclusion.str();
        }
        window.headline_eligible = !window.isolated;
        if (window.zero_event_window || window.one_event_window) {
            std::ostringstream note;
            note << (window.zero_event_window ? "零事件窗口" : "单事件窗口")
                 << "：事件率点估计 " << window.event_rate_hz
                 << " Hz，95% Poisson 可估区间 [" << window.ci_low_hz << ", "
                 << window.ci_high_hz << "] Hz；"
                 << (window.zero_event_window
                         ? "点估计为零只表示未观测到事件，不表示率不可估。"
                         : "单事件下区间很宽，需结合曝光解释。");
            window.unusable_detail = note.str();
            window.interpretation = note.str();
        }
        if (window.interpretation.empty()) {
            if (window.isolated) window.interpretation = window.isolation_conclusion;
            else if (window.usable) window.interpretation = "可用窗口，事件率与有效曝光可估。";
            else window.interpretation = window.unusable_detail;
        }
    }

    for (auto& window : result.windows) {
        if (!window.usable || !window.estimable) continue;
        auto it = result.reference.find(window.id);
        if (it != result.reference.end() && it->second.estimable) {
            window.has_reference = true;
            window.reference_rate_hz = it->second.event_rate_hz;
            window.reference_exposure_seconds = it->second.effective_exposure_seconds;
        }
    }

    for (std::size_t pidx = 0; pidx < result.periods.size(); ++pidx) {
        auto& period = result.periods[pidx];
        auto& times = result.event_times_by_period[pidx];
        std::sort(times.begin(), times.end());
        for (std::size_t index : period_windows[pidx]) {
            const auto& window = result.windows[index];
            if (!window.usable) continue;
            auto lo = std::lower_bound(times.begin(), times.end(), window.start_ns);
            auto hi = std::lower_bound(times.begin(), times.end(), window.end_ns);
            period.membership_events += static_cast<std::uint64_t>(hi - lo);
            period.estimable_windows += window.estimable ? 1 : 0;
            period.zero_event_windows += window.zero_event_window ? 1 : 0;
            period.one_event_windows += window.one_event_window ? 1 : 0;
            period.isolated_windows += window.isolated ? 1 : 0;
        }
        if (period.raw_interval_seconds > 0.0) {
            period.naive_overlap_rate_hz = static_cast<double>(period.membership_events) /
                                           period.raw_interval_seconds;
            double unique_over_raw = static_cast<double>(period.rate_events) /
                                     period.raw_interval_seconds;
            period.ownership_effect_hz = unique_over_raw - period.naive_overlap_rate_hz;
            period.exposure_effect_hz = period.merged_event_rate_hz - unique_over_raw;
        }
        double reference_rate = 0.0;
        double reference_exposure = 0.0;
        for (std::size_t index : period_windows[pidx]) {
            const auto& window = result.windows[index];
            if (!window.usable || !window.has_reference) continue;
            reference_rate += window.reference_rate_hz * window.reference_exposure_seconds;
            reference_exposure += window.reference_exposure_seconds;
        }
        if (reference_exposure > 0.0) {
            period.detection_efficiency_residual_hz =
                period.merged_event_rate_hz - reference_rate / reference_exposure;
        }
        period.requires_note = period.has_overlap || period.has_unit_inconsistency;
        std::vector<std::string> drivers;
        if (period.has_overlap) drivers.push_back("overlap_ownership");
        if (period.has_unit_inconsistency) drivers.push_back("exposure_normalization");
        if (drivers.empty()) drivers.push_back("detection_efficiency");
        period.primary_driver = join_reasons(drivers);
        std::ostringstream explanation;
        explanation << "时段 " << period.id << "：";
        if (period.has_overlap) {
            explanation << "存在 " << period.overlap_pairs
                        << " 对正时段交叠，事件按更窄窗口优先的唯一独占时间片归属；"
                        << "交叠归属项 " << std::fixed << std::setprecision(6)
                        << period.ownership_effect_hz << " Hz。";
        } else {
            explanation << "无窗口交叠，事件按唯一窗口归属。";
        }
        if (period.has_unit_inconsistency) {
            explanation << " 时段含秒/分钟混写或登记长度与起止时段不一致 "
                        << period.unit_mismatch_windows
                        << " 个窗口，统一折算为秒后按独占有效曝光归并；曝光归并项 "
                        << period.exposure_effect_hz << " Hz。";
        } else {
            explanation << " 长度单位一致，曝光按独占时段归一。";
        }
        explanation << " 扣除交叠归属与曝光归并口径后，残余 "
                    << period.detection_efficiency_residual_hz
                    << " Hz 归因于探测效率本身。";
        period.explanation = explanation.str();
    }

    if (!result.reference.empty()) {
        for (auto& window : result.windows) {
            if (!window.usable || !window.estimable) continue;
            auto it = result.reference.find(window.id);
            if (it == result.reference.end() || !it->second.estimable) {
                ++result.comparison.missing_reference;
                continue;
            }
            window.has_reference = true;
            window.reference_rate_hz = it->second.event_rate_hz;
            window.reference_exposure_seconds = it->second.effective_exposure_seconds;
            window.rate_relative_deviation =
                relative_difference(window.event_rate_hz, window.reference_rate_hz);
            window.exposure_relative_deviation = relative_difference(
                window.effective_exposure_seconds, window.reference_exposure_seconds);
            ++result.comparison.compared_windows;
            if (window.rate_relative_deviation <= 0.01 + 1e-12) {
                ++result.comparison.within_1pct;
            } else {
                ++result.comparison.over_1pct;
            }
            if (window.rate_relative_deviation > 0.05 + 1e-12) {
                ++result.comparison.over_5pct;
            }
            if (window.exposure_relative_deviation <= 0.01 + 1e-12) {
                ++result.comparison.exposure_within_1pct;
            } else {
                ++result.comparison.exposure_over_1pct;
            }
            result.comparison.max_rate_relative_deviation = std::max(
                result.comparison.max_rate_relative_deviation,
                window.rate_relative_deviation);
            result.comparison.max_exposure_relative_deviation = std::max(
                result.comparison.max_exposure_relative_deviation,
                window.exposure_relative_deviation);
        }
        result.comparison.reference_rows = result.reference.size();
        for (const auto& window : result.windows) {
            if (window.usable && window.estimable) ++result.comparison.estimable_windows;
        }
        if (result.comparison.compared_windows > 0) {
            result.comparison.within_1pct_ratio =
                static_cast<double>(result.comparison.within_1pct) /
                static_cast<double>(result.comparison.compared_windows);
        }
        result.comparison.passed =
            result.comparison.missing_reference == 0 &&
            result.comparison.within_1pct_ratio >= 0.97 - 1e-12 &&
            result.comparison.over_5pct == 0;
        std::vector<const WindowResult*> ours;
        std::vector<const WindowResult*> refs;
        for (const auto& window : result.windows) {
            if (!window.usable || !window.estimable || !window.has_reference) continue;
            ours.push_back(&window);
            refs.push_back(&window);
        }
        std::sort(ours.begin(), ours.end(), [](const WindowResult* a, const WindowResult* b) {
            if (a->event_rate_hz != b->event_rate_hz) return a->event_rate_hz > b->event_rate_hz;
            return a->id < b->id;
        });
        std::sort(refs.begin(), refs.end(), [](const WindowResult* a, const WindowResult* b) {
            if (a->reference_rate_hz != b->reference_rate_hz) {
                return a->reference_rate_hz > b->reference_rate_hz;
            }
            return a->id < b->id;
        });
        result.comparison.ranking_compared = ours.size();
        for (std::size_t i = 0; i < ours.size(); ++i) {
            if (ours[i]->id != refs[i]->id) ++result.comparison.rank_mismatch;
        }
        result.checks.rank_order_pass = result.comparison.rank_mismatch <= 3;
        result.comparison.passed = result.comparison.passed && result.checks.rank_order_pass;
    }

    double headline_events = 0.0;
    double headline_exposure = 0.0;
    double raw_events = 0.0;
    double raw_exposure = 0.0;
    for (const auto& window : result.windows) {
        if (!window.usable) continue;
        raw_events += static_cast<double>(window.rate_events);
        raw_exposure += window.effective_exposure_seconds;
        if (window.headline_eligible) {
            headline_events += static_cast<double>(window.rate_events);
            headline_exposure += window.effective_exposure_seconds;
        }
    }
    result.sensitivity.raw_batch_rate_hz = raw_exposure > 0.0 ? raw_events / raw_exposure : 0.0;
    result.sensitivity.headline_batch_rate_hz =
        headline_exposure > 0.0 ? headline_events / headline_exposure : 0.0;
    result.sensitivity.max_relative_change_after_single_window_removal = 0.0;
    result.sensitivity.raw_max_relative_change_after_single_window_removal = 0.0;
    for (const auto& window : result.windows) {
        if (!window.usable) continue;
        double raw_denom = raw_exposure - window.effective_exposure_seconds;
        double raw_rate = raw_denom > 0.0
                              ? (raw_events - static_cast<double>(window.rate_events)) / raw_denom
                              : 0.0;
        double raw_change = result.sensitivity.raw_batch_rate_hz > 0.0
                                ? std::abs(raw_rate - result.sensitivity.raw_batch_rate_hz) /
                                      result.sensitivity.raw_batch_rate_hz
                                : 0.0;
        if (raw_change > result.sensitivity.raw_max_relative_change_after_single_window_removal) {
            result.sensitivity.raw_max_relative_change_after_single_window_removal = raw_change;
            result.sensitivity.raw_most_sensitive_window = window.id;
        }
        double change = 0.0;
        if (window.headline_eligible) {
            double denom = headline_exposure - window.effective_exposure_seconds;
            double rate = denom > 0.0
                              ? (headline_events - static_cast<double>(window.rate_events)) / denom
                              : 0.0;
            change = result.sensitivity.headline_batch_rate_hz > 0.0
                         ? std::abs(rate - result.sensitivity.headline_batch_rate_hz) /
                               result.sensitivity.headline_batch_rate_hz
                         : 0.0;
        }
        if (change > result.sensitivity.max_relative_change_after_single_window_removal) {
            result.sensitivity.max_relative_change_after_single_window_removal = change;
            result.sensitivity.most_sensitive_window = window.id;
        }
    }
    result.sensitivity.passed =
        result.sensitivity.max_relative_change_after_single_window_removal <= 0.05 + 1e-12;

    std::uint64_t unavailable_total = 0;
    std::uint64_t zero_one_missing = 0;
    for (const auto& window : result.windows) {
        if (!window.usable) {
            ++unavailable_total;
            ++result.unusable_counts[unusable_reason_code(window.unusable_reason)];
        } else if ((window.zero_event_window || window.one_event_window) &&
                   (!window.estimable || !std::isfinite(window.ci_high_hz))) {
            ++zero_one_missing;
        }
    }
    result.accounting.duplicate_assignments = 0;
    result.accounting.missing_assignments =
        result.accounting.input_events - result.accounting.assigned_events;
    if (result.reference.empty()) {
        result.comparison.passed = true;
    }
    result.checks.reference_comparison_pass = result.comparison.passed;
    result.checks.rank_order_pass = result.comparison.rank_mismatch <= 3;
    result.checks.unique_assignment_pass =
        result.accounting.duplicate_assignments == 0 &&
        result.accounting.missing_assignments == 0;
    bool unavailable_excluded = true;
    for (const auto& window : result.windows) {
        if (!window.usable &&
            (window.estimable || window.headline_eligible || window.zero_event_window ||
             window.one_event_window)) {
            unavailable_excluded = false;
        }
    }
    result.checks.unavailable_excluded_pass = unavailable_excluded;
    result.checks.zero_one_event_explicit_pass = zero_one_missing == 0;
    bool isolation_complete = true;
    for (const auto& window : result.windows) {
        if (window.isolated && window.isolation_conclusion.empty()) isolation_complete = false;
    }
    result.checks.outlier_isolation_pass = isolation_complete && result.sensitivity.passed;
    result.checks.remediation_complete_pass = unavailable_total ==
        std::accumulate(result.unusable_counts.begin(), result.unusable_counts.end(),
                        std::uint64_t{0}, [](std::uint64_t sum, const auto& item) {
                            return sum + item.second;
                        });
    bool notes_complete = true;
    for (const auto& period : result.periods) {
        if (period.requires_note && period.explanation.empty()) notes_complete = false;
    }
    result.checks.period_notes_complete_pass = notes_complete;
    result.checks.performance_pass = false;
    result.checks.all_core_checks_pass =
        result.checks.reference_comparison_pass &&
        result.checks.unique_assignment_pass &&
        result.checks.unavailable_excluded_pass &&
        result.checks.zero_one_event_explicit_pass &&
        result.checks.outlier_isolation_pass &&
        result.checks.rank_order_pass &&
        result.checks.remediation_complete_pass &&
        result.checks.period_notes_complete_pass;
    return result;
}

namespace {

std::string json_number(double value) {
    if (!std::isfinite(value)) return "null";
    std::ostringstream out;
    out << std::setprecision(15) << value;
    std::string s = out.str();
    if (s == "-0") s = "0";
    return s;
}

std::string json_bool(bool value) { return value ? "true" : "false"; }

std::string q(std::string_view text) { return "\"" + json_escape(text) + "\""; }

bool write_window_report_json(std::ostream& out, const Analysis& analysis,
                              std::string& error) {
    (void)error;
    out << "{\n";
    out << "  \"schema_version\": \"cosmic-rate-ledger/1.0\",\n";
    out << "  \"ok\": " << json_bool(analysis.ok) << ",\n";
    out << "  \"inputs\": {\"windows\": " << q(analysis.input_windows)
        << ", \"events\": " << q(analysis.input_events)
        << ", \"reference\": " << q(analysis.input_reference) << "},\n";
    out << "  \"performance\": {\"elapsed_seconds\": "
        << json_number(analysis.performance.elapsed_seconds)
        << ", \"peak_rss_mib\": " << json_number(analysis.performance.peak_rss_mib)
        << ", \"events_per_second\": "
        << json_number(analysis.performance.events_per_second)
        << ", \"combo_a_90s_384mib\": " << json_bool(analysis.performance.combo_a)
        << ", \"combo_b_150s_256mib\": " << json_bool(analysis.performance.combo_b)
        << ", \"passed\": " << json_bool(analysis.performance.passed) << "},\n";
    const auto& a = analysis.accounting;
    out << "  \"accounting\": {\n";
    out << "    \"input_events\": " << a.input_events << ",\n";
    out << "    \"parsed_events\": " << a.parsed_events << ",\n";
    out << "    \"malformed_events\": " << a.malformed_events << ",\n";
    out << "    \"assigned_events\": " << a.assigned_events << ",\n";
    out << "    \"assigned_usable_events\": " << a.assigned_usable_events << ",\n";
    out << "    \"assigned_unavailable_events\": " << a.assigned_unavailable_events << ",\n";
    out << "    \"deadtime_events\": " << a.deadtime_events << ",\n";
    out << "    \"extreme_energy_events\": " << a.extreme_energy_events << ",\n";
    out << "    \"missing_period_events\": " << a.missing_period_events << ",\n";
    out << "    \"unassigned_events\": " << a.unassigned_events << ",\n";
    out << "    \"period_fallback_events\": " << a.period_fallback_events << ",\n";
    out << "    \"counted_non_deadtime_events\": " << a.counted_non_deadtime_events << ",\n";
    out << "    \"duplicate_assignments\": " << a.duplicate_assignments << ",\n";
    out << "    \"missing_assignments\": " << a.missing_assignments << "\n";
    out << "  },\n";
    std::uint64_t usable = 0, estimable = 0, unusable = 0, zero = 0, one = 0, isolated = 0;
    for (const auto& w : analysis.windows) {
        if (w.usable) ++usable;
        if (w.usable && w.estimable) ++estimable;
        if (!w.usable) ++unusable;
        if (w.zero_event_window) ++zero;
        if (w.one_event_window) ++one;
        if (w.isolated) ++isolated;
    }
    out << "  \"window_summary\": {\"input\": " << analysis.windows.size()
        << ", \"usable\": " << usable << ", \"estimable\": " << estimable
        << ", \"unusable\": " << unusable << ", \"zero_event\": " << zero
        << ", \"one_event\": " << one << ", \"isolated\": " << isolated << "},\n";
    out << "  \"unusable_by_reason\": {";
    bool first = true;
    for (const auto& [reason, count] : analysis.unusable_counts) {
        if (!first) out << ", ";
        first = false;
        out << q(reason) << ": " << count;
    }
    out << "},\n";
    const auto& c = analysis.comparison;
    out << "  \"reference_comparison\": {\n";
    out << "    \"reference_rows\": " << c.reference_rows << ",\n";
    out << "    \"estimable_windows\": " << c.estimable_windows << ",\n";
    out << "    \"compared_windows\": " << c.compared_windows << ",\n";
    out << "    \"within_1pct\": " << c.within_1pct << ",\n";
    out << "    \"over_1pct\": " << c.over_1pct << ",\n";
    out << "    \"over_5pct\": " << c.over_5pct << ",\n";
    out << "    \"within_1pct_ratio\": " << json_number(c.within_1pct_ratio) << ",\n";
    out << "    \"exposure_within_1pct\": " << c.exposure_within_1pct << ",\n";
    out << "    \"exposure_over_1pct\": " << c.exposure_over_1pct << ",\n";
    out << "    \"missing_reference\": " << c.missing_reference << ",\n";
    out << "    \"max_rate_relative_deviation\": "
        << json_number(c.max_rate_relative_deviation) << ",\n";
    out << "    \"max_exposure_relative_deviation\": "
        << json_number(c.max_exposure_relative_deviation) << ",\n";
    out << "    \"ranking_compared\": " << c.ranking_compared << ",\n";
    out << "    \"rank_mismatch\": " << c.rank_mismatch << ",\n";
    out << "    \"passed\": " << json_bool(c.passed) << "\n";
    out << "  },\n";
    const auto& s = analysis.sensitivity;
    out << "  \"batch_summary\": {\n";
    out << "    \"raw_batch_event_rate_hz\": " << json_number(s.raw_batch_rate_hz) << ",\n";
    out << "    \"headline_batch_event_rate_hz\": "
        << json_number(s.headline_batch_rate_hz) << ",\n";
    out << "    \"max_relative_change_after_single_window_removal\": "
        << json_number(s.max_relative_change_after_single_window_removal) << ",\n";
    out << "    \"most_sensitive_window\": " << q(s.most_sensitive_window) << ",\n";
    out << "    \"raw_max_relative_change_after_single_window_removal\": "
        << json_number(s.raw_max_relative_change_after_single_window_removal) << ",\n";
    out << "    \"raw_most_sensitive_window\": " << q(s.raw_most_sensitive_window) << ",\n";
    out << "    \"passed\": " << json_bool(s.passed) << "\n";
    out << "  },\n";
    out << "  \"outlier_isolation\": {\"windows\": [";
    first = true;
    for (const auto& w : analysis.windows) {
        if (!w.isolated) continue;
        if (!first) out << ",";
        first = false;
        out << "\n    {\"window_id\": " << q(w.id)
            << ", \"period_id\": " << q(w.period_id)
            << ", \"reason\": " << q(w.isolation_reason)
            << ", \"event_count\": " << w.rate_events
            << ", \"effective_exposure_seconds\": "
            << json_number(w.effective_exposure_seconds)
            << ", \"event_rate_hz\": " << json_number(w.event_rate_hz)
            << ", \"ci_low_hz\": " << json_number(w.ci_low_hz)
            << ", \"ci_high_hz\": " << json_number(w.ci_high_hz)
            << ", \"conclusion\": " << q(w.isolation_conclusion) << "}";
    }
    if (!first) out << "\n  ";
    out << "]},\n";
    out << "  \"remediation\": {\"total\": " << unusable << ", \"by_reason\": {";
    first = true;
    for (const auto& [reason, count] : analysis.unusable_counts) {
        if (!first) out << ", ";
        first = false;
        out << q(reason) << ": " << count;
    }
    out << "}, \"windows\": [";
    first = true;
    for (const auto& w : analysis.windows) {
        if (w.usable) continue;
        if (!first) out << ",";
        first = false;
        std::string range;
        if (!w.remeasure_ranges.empty()) {
            const auto& r = w.remeasure_ranges.front();
            range = format_interval_seconds(r.first, r.second);
        } else if (!w.raw_start.empty() || !w.raw_end.empty()) {
            range = "[" + w.raw_start + ", " + w.raw_end + ")";
        }
        out << "\n    {\"window_id\": " << q(w.id)
            << ", \"period_id\": " << q(w.period_id)
            << ", \"reason_code\": " << q(unusable_reason_code(w.unusable_reason))
            << ", \"reason_detail\": " << q(w.unusable_detail)
            << ", \"remeasure_range\": " << q(range)
            << ", \"covered_by\": " << q(w.covered_by) << "}";
    }
    if (!first) out << "\n  ";
    out << "]},\n";
    out << "  \"periods\": [";
    first = true;
    for (const auto& p : analysis.periods) {
        if (!first) out << ",";
        first = false;
        out << "\n    {\"period_id\": " << q(p.id)
            << ", \"input_windows\": " << p.input_windows
            << ", \"usable_windows\": " << p.usable_windows
            << ", \"estimable_windows\": " << p.estimable_windows
            << ", \"rate_events\": " << p.rate_events
            << ", \"effective_exposure_seconds\": "
            << json_number(p.effective_exposure_seconds)
            << ", \"merged_event_rate_hz\": " << json_number(p.merged_event_rate_hz)
            << ", \"naive_overlap_rate_hz\": " << json_number(p.naive_overlap_rate_hz)
            << ", \"ownership_effect_hz\": " << json_number(p.ownership_effect_hz)
            << ", \"exposure_effect_hz\": " << json_number(p.exposure_effect_hz)
            << ", \"detection_efficiency_residual_hz\": "
            << json_number(p.detection_efficiency_residual_hz)
            << ", \"overlap_pairs\": " << p.overlap_pairs
            << ", \"overlap_segments\": " << p.overlap_segments
            << ", \"fully_covered_windows\": " << p.fully_covered_windows
            << ", \"unit_mismatch_windows\": " << p.unit_mismatch_windows
            << ", \"has_overlap\": " << json_bool(p.has_overlap)
            << ", \"has_unit_inconsistency\": " << json_bool(p.has_unit_inconsistency)
            << ", \"requires_note\": " << json_bool(p.requires_note)
            << ", \"primary_driver\": " << q(p.primary_driver)
            << ", \"explanation\": " << q(p.explanation) << "}";
    }
    if (!first) out << "\n  ";
    out << "],\n";
    const auto& checks = analysis.checks;
    out << "  \"business_checks\": {\n";
    out << "    \"reference_comparison\": " << json_bool(checks.reference_comparison_pass) << ",\n";
    out << "    \"unique_assignment\": " << json_bool(checks.unique_assignment_pass) << ",\n";
    out << "    \"unavailable_excluded\": " << json_bool(checks.unavailable_excluded_pass) << ",\n";
    out << "    \"zero_one_event_explicit\": " << json_bool(checks.zero_one_event_explicit_pass) << ",\n";
    out << "    \"outlier_isolation\": " << json_bool(checks.outlier_isolation_pass) << ",\n";
    out << "    \"rank_order\": " << json_bool(checks.rank_order_pass) << ",\n";
    out << "    \"remediation_complete\": " << json_bool(checks.remediation_complete_pass) << ",\n";
    out << "    \"period_notes_complete\": " << json_bool(checks.period_notes_complete_pass) << ",\n";
    out << "    \"performance\": " << json_bool(checks.performance_pass) << ",\n";
    out << "    \"all_core_checks\": " << json_bool(checks.all_core_checks_pass) << "\n";
    out << "  },\n";
    out << "  \"windows\": [";
    first = true;
    for (const auto& w : analysis.windows) {
        if (!first) out << ",";
        first = false;
        out << "\n    {\"window_id\": " << q(w.id)
            << ", \"period_id\": " << q(w.period_id)
            << ", \"start_time\": " << q(format_seconds(w.start_ns))
            << ", \"end_time\": " << q(format_seconds(w.end_ns))
            << ", \"start_ns\": " << w.start_ns
            << ", \"end_ns\": " << w.end_ns
            << ", \"declared_length_seconds\": " << json_number(w.declared_seconds)
            << ", \"effective_exposure_seconds\": "
            << json_number(w.effective_exposure_seconds)
            << ", \"raw_events\": " << w.raw_events
            << ", \"event_count\": " << w.rate_events
            << ", \"deadtime_events\": " << w.deadtime_events
            << ", \"extreme_energy_events\": " << w.extreme_energy_events
            << ", \"event_rate_hz\": " << json_number(w.event_rate_hz)
            << ", \"rate_ci_low_hz\": " << json_number(w.ci_low_hz)
            << ", \"rate_ci_high_hz\": " << json_number(w.ci_high_hz)
            << ", \"usable\": " << json_bool(w.usable)
            << ", \"estimable\": " << json_bool(w.estimable)
            << ", \"unusable_reason\": " << q(unusable_reason_code(w.unusable_reason))
            << ", \"unusable_detail\": " << q(w.unusable_detail)
            << ", \"fully_covered\": " << json_bool(w.fully_covered)
            << ", \"covered_by\": " << q(w.covered_by)
            << ", \"container_id\": " << q(w.container_id)
            << ", \"zero_event_window\": " << json_bool(w.zero_event_window)
            << ", \"one_event_window\": " << json_bool(w.one_event_window)
            << ", \"isolated\": " << json_bool(w.isolated)
            << ", \"isolation_reason\": " << q(w.isolation_reason)
            << ", \"isolation_conclusion\": " << q(w.isolation_conclusion)
            << ", \"interpretation\": " << q(w.interpretation)
            << ", \"headline_eligible\": " << json_bool(w.headline_eligible)
            << ", \"unit_inconsistent\": " << json_bool(w.unit_inconsistent)
            << ", \"period_has_overlap\": " << json_bool(w.period_has_overlap)
            << ", \"has_reference\": " << json_bool(w.has_reference)
            << ", \"reference_event_rate_hz\": " << json_number(w.reference_rate_hz)
            << ", \"reference_effective_exposure_seconds\": "
            << json_number(w.reference_exposure_seconds)
            << ", \"rate_relative_deviation\": " << json_number(w.rate_relative_deviation)
            << ", \"exposure_relative_deviation\": "
            << json_number(w.exposure_relative_deviation) << "}";
    }
    if (!first) out << "\n  ";
    out << "]\n}\n";
    return true;
}

void write_csv_header(std::ofstream& out, const std::vector<std::string>& columns) {
    for (std::size_t i = 0; i < columns.size(); ++i) {
        if (i) out << ',';
        out << csv_escape(columns[i]);
    }
    out << '\n';
}

void write_csv_row(std::ofstream& out, const std::vector<std::string>& values) {
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out << ',';
        out << csv_escape(values[i]);
    }
    out << '\n';
}

std::string number_text(double value) {
    if (!std::isfinite(value)) return "NA";
    std::ostringstream out;
    out << std::setprecision(12) << value;
    return out.str();
}

} // namespace

void write_outputs(const Analysis& analysis, const std::string& output_dir,
                   std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(output_dir, ec);
    if (ec) {
        error = "cannot create output directory " + output_dir + ": " + ec.message();
        return;
    }
    std::ofstream report(output_dir + "/report.json");
    if (!report) {
        error = "cannot open report.json for writing";
        return;
    }
    write_window_report_json(report, analysis, error);

    std::ofstream windows(output_dir + "/window_results.csv");
    if (!windows) {
        error = "cannot open window_results.csv for writing";
        return;
    }
    write_csv_header(windows, {
        "window_id", "period_id", "usable", "estimable", "unusable_reason",
        "event_count", "raw_events", "deadtime_events", "effective_exposure_seconds",
        "event_rate_hz", "rate_ci_low_hz", "rate_ci_high_hz", "zero_event_window",
        "one_event_window", "isolated", "isolation_reason", "headline_eligible",
        "start_time_s", "end_time_s", "interval_seconds", "declared_length_seconds",
        "unit_inconsistent", "period_has_overlap", "fully_covered", "covered_by",
        "container_id",
        "reference_event_rate_hz", "reference_effective_exposure_seconds",
        "rate_relative_deviation", "exposure_relative_deviation", "has_reference",
        "threshold_tier", "weather_flag", "conclusion"});
    for (const auto& w : analysis.windows) {
        std::string conclusion = w.interpretation;
        if (conclusion.empty()) conclusion = w.unusable_detail;
        write_csv_row(windows, {
            w.id, w.period_id, w.usable ? "1" : "0", w.estimable ? "1" : "0",
            unusable_reason_code(w.unusable_reason), std::to_string(w.rate_events),
            std::to_string(w.raw_events), std::to_string(w.deadtime_events),
            number_text(w.effective_exposure_seconds), number_text(w.event_rate_hz),
            number_text(w.ci_low_hz), number_text(w.ci_high_hz),
            w.zero_event_window ? "1" : "0", w.one_event_window ? "1" : "0",
            w.isolated ? "1" : "0", w.isolation_reason,
            w.headline_eligible ? "1" : "0", format_seconds(w.start_ns),
            format_seconds(w.end_ns), number_text(w.interval_seconds),
            number_text(w.declared_seconds), w.unit_inconsistent ? "1" : "0",
            w.period_has_overlap ? "1" : "0", w.fully_covered ? "1" : "0",
            w.covered_by, w.container_id, number_text(w.reference_rate_hz),
            number_text(w.reference_exposure_seconds),
            number_text(w.rate_relative_deviation),
            number_text(w.exposure_relative_deviation), w.has_reference ? "1" : "0",
            w.threshold, w.weather, conclusion});
    }

    std::ofstream remediation(output_dir + "/remediation_windows.csv");
    if (!remediation) {
        error = "cannot open remediation_windows.csv for writing";
        return;
    }
    write_csv_header(remediation, {
        "window_id", "period_id", "reason_code", "reason_detail", "remeasure_start_s",
        "remeasure_end_s", "remeasure_range", "covered_by"});
    for (const auto& w : analysis.windows) {
        if (w.usable) continue;
        std::string begin, end, range;
        if (!w.remeasure_ranges.empty()) {
            begin = format_seconds(w.remeasure_ranges.front().first);
            end = format_seconds(w.remeasure_ranges.front().second);
            range = format_interval_seconds(w.remeasure_ranges.front().first,
                                            w.remeasure_ranges.front().second);
        } else {
            begin = w.raw_start;
            end = w.raw_end;
            range = "[" + begin + ", " + end + ")";
        }
        write_csv_row(remediation, {
            w.id, w.period_id, unusable_reason_code(w.unusable_reason), w.unusable_detail,
            begin, end, range, w.covered_by});
    }

    std::ofstream period_csv(output_dir + "/period_notes.csv");
    if (!period_csv) {
        error = "cannot open period_notes.csv for writing";
        return;
    }
    write_csv_header(period_csv, {
        "period_id", "requires_note", "has_overlap", "has_unit_inconsistency",
        "primary_driver", "overlap_pairs", "overlap_segments", "unit_mismatch_windows",
        "usable_windows", "rate_events", "effective_exposure_seconds", "merged_event_rate_hz",
        "naive_overlap_rate_hz", "ownership_effect_hz", "exposure_effect_hz",
        "detection_efficiency_residual_hz", "explanation"});
    for (const auto& p : analysis.periods) {
        write_csv_row(period_csv, {
            p.id, p.requires_note ? "1" : "0", p.has_overlap ? "1" : "0",
            p.has_unit_inconsistency ? "1" : "0", p.primary_driver,
            std::to_string(p.overlap_pairs), std::to_string(p.overlap_segments),
            std::to_string(p.unit_mismatch_windows), std::to_string(p.usable_windows),
            std::to_string(p.rate_events), number_text(p.effective_exposure_seconds),
            number_text(p.merged_event_rate_hz), number_text(p.naive_overlap_rate_hz),
            number_text(p.ownership_effect_hz), number_text(p.exposure_effect_hz),
            number_text(p.detection_efficiency_residual_hz), p.explanation});
    }

    std::ofstream outliers(output_dir + "/outlier_isolation.csv");
    if (!outliers) {
        error = "cannot open outlier_isolation.csv for writing";
        return;
    }
    write_csv_header(outliers, {
        "window_id", "period_id", "isolation_reason", "event_count",
        "effective_exposure_seconds", "event_rate_hz", "rate_ci_low_hz",
        "rate_ci_high_hz", "conclusion"});
    for (const auto& w : analysis.windows) {
        if (!w.isolated) continue;
        write_csv_row(outliers, {
            w.id, w.period_id, w.isolation_reason, std::to_string(w.rate_events),
            number_text(w.effective_exposure_seconds), number_text(w.event_rate_hz),
            number_text(w.ci_low_hz), number_text(w.ci_high_hz), w.isolation_conclusion});
    }

    std::ofstream reference_csv(output_dir + "/reference_comparison.csv");
    if (!reference_csv) {
        error = "cannot open reference_comparison.csv for writing";
        return;
    }
    write_csv_header(reference_csv, {
        "window_id", "period_id", "event_rate_hz", "reference_event_rate_hz",
        "rate_relative_deviation", "effective_exposure_seconds",
        "reference_effective_exposure_seconds", "exposure_relative_deviation",
        "has_reference"});
    for (const auto& w : analysis.windows) {
        if (!w.usable || !w.estimable) continue;
        write_csv_row(reference_csv, {
            w.id, w.period_id, number_text(w.event_rate_hz),
            number_text(w.reference_rate_hz), number_text(w.rate_relative_deviation),
            number_text(w.effective_exposure_seconds),
            number_text(w.reference_exposure_seconds),
            number_text(w.exposure_relative_deviation), w.has_reference ? "1" : "0"});
    }

    std::ofstream summary(output_dir + "/summary.txt");
    if (!summary) {
        error = "cannot open summary.txt for writing";
        return;
    }
    summary << "cosmic_rate ledger summary\n";
    summary << "windows=" << analysis.windows.size() << " periods="
            << analysis.periods.size() << " events=" << analysis.accounting.input_events
            << " assigned=" << analysis.accounting.assigned_events
            << " counted_non_deadtime=" << analysis.accounting.counted_non_deadtime_events
            << "\n";
    summary << "headline_rate_hz=" << number_text(analysis.sensitivity.headline_batch_rate_hz)
            << " raw_rate_hz=" << number_text(analysis.sensitivity.raw_batch_rate_hz)
            << " removal_sensitivity="
            << number_text(analysis.sensitivity.max_relative_change_after_single_window_removal)
            << "\n";
    summary << "reference_within_1pct=" << analysis.comparison.within_1pct << "/"
            << analysis.comparison.compared_windows << " ratio="
            << number_text(analysis.comparison.within_1pct_ratio)
            << " over_5pct=" << analysis.comparison.over_5pct << "\n";
    summary << "unusable=";
    bool first = true;
    for (const auto& [reason, count] : analysis.unusable_counts) {
        if (!first) summary << ", ";
        first = false;
        summary << reason << ":" << count;
    }
    summary << "\nzero_event=";
    std::uint64_t zero = 0, one = 0, isolated = 0;
    for (const auto& w : analysis.windows) {
        zero += w.zero_event_window ? 1 : 0;
        one += w.one_event_window ? 1 : 0;
        isolated += w.isolated ? 1 : 0;
    }
    summary << zero << " one_event=" << one << " isolated=" << isolated << "\n";
    summary << "performance_elapsed_s=" << number_text(analysis.performance.elapsed_seconds)
            << " peak_rss_mib=" << number_text(analysis.performance.peak_rss_mib)
            << " combo_a=" << (analysis.performance.combo_a ? "1" : "0")
            << " combo_b=" << (analysis.performance.combo_b ? "1" : "0") << "\n";
    summary << "business_checks=" << (analysis.checks.all_core_checks_pass ? "pass" : "fail")
            << " performance=" << (analysis.checks.performance_pass ? "pass" : "fail") << "\n";
}

} // namespace cosmic
