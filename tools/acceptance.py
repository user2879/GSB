#!/usr/bin/env python3
"""Independent acceptance checks for the seedlab kernel.

This script uses only the Python standard library.  It reads the canonical
observation/reference CSV contract and the CSV files emitted by the kernel,
then recomputes the business thresholds from the raw records.  It can also
launch the kernel once and measure wall time and child peak RSS.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import resource
import subprocess
import sys
import time
from collections import defaultdict
from pathlib import Path


MAE_LIMIT = 0.025
SPAN_RATIO_LIMIT = 1.2
COVERAGE_LIMIT = 0.90
KENDALL_LIMIT = 0.92
ZERO_DRIFT_FRACTION = 0.05
SHIFT_RETURN_LIMIT = 0.03
SHIFT_JUMP_MULTIPLE = 1.5
DEFAULT_TIME_LIMIT = 12.0
DEFAULT_RSS_LIMIT_MIB = 384.0

DEFAULT_MIN_OBSERVATION_DAYS = 30
DEFAULT_MIN_TOTAL_SAMPLES = 1000
DEFAULT_MIN_MEDIAN_SAMPLE = 50
DEFAULT_MIN_POST_SHIFT_DAYS = 10
DEFAULT_MIN_POST_SHIFT_SAMPLES = 200
DEFAULT_ZERO_SPARSE_SAMPLE = 100


BATCH_ALIASES = [
    "batch_id", "batchid", "batchno", "batchcode", "batch_number",
    "seed_batch", "seedbatch", "batch", "lot_id", "lotid", "lot_no",
    "lotno", "lot", "批次编号", "批次号", "种子批次", "批号", "批编号", "批次",
]
COUNT_ALIASES = [
    "germinated_count", "germination_count", "germcount",
    "germination_number", "germinated_seeds", "sprout_count",
    "sprouted_count", "germinated", "germination", "count",
    "发芽计数", "发芽数量", "发芽数", "萌发计数", "萌发数", "出芽计数", "计数",
]
SAMPLE_ALIASES = [
    "sample_size", "samplecount", "sampling_grains", "sampling_count",
    "samples", "sample_grains", "seed_count", "seeds", "number_of_seeds",
    "total_seeds", "n_grains", "n", "粒数", "抽样粒数", "抽样数量",
    "样本粒数", "样本数", "抽检粒数", "抽检数量", "取样粒数", "播种粒数",
    "抽样样本数",
]
STORAGE_ALIASES = [
    "storage_days", "cumulative_storage_days", "cumulative_save_days",
    "storage_age", "storage_duration", "save_days",
    "累计保存天数", "累计存储天数", "保存天数", "贮藏天数", "存放天数",
]
DAY_ALIASES = [
    "observation_day", "day", "day_index", "day_number", "day_no",
    "record_day", "test_day", "sequence", "seq", "index",
    "observation_index", "观测日", "观察日", "观测天数", "日期序号", "序号", "天",
]
REFERENCE_ALIASES = [
    "reference_value", "referenceviability", "reference", "ref_value",
    "ground_truth", "groundtruth", "ground_truth_value", "true_viability",
    "true_value", "independent_reference", "full_review_reference", "ref",
    "truth", "活力参考值", "全量复核参考值", "独立全量复核参考值", "参考值",
    "复核参考值", "全量复核", "真实活力", "标准值",
]
CATEGORY_ALIASES = ["category", "batch_category", "kind", "type", "类别", "分类"]
SPAN_ALIASES = ["span_days", "span", "observation_span", "duration_days", "跨度天数", "跨度"]


def read_csv_rows(path: Path) -> list[dict[str, str]]:
    with path.open("r", encoding="utf-8-sig", newline="") as handle:
        return list(csv.DictReader(handle))


def normalized_header(value: object) -> str:
    text = str(value or "")
    return "".join(ch.lower() for ch in text if not ch.isspace() and (ch.isalnum() or ord(ch) > 127))


def field(row: dict[str, str], aliases: list[str]) -> str:
    lookup = {normalized_header(key): value for key, value in row.items() if key is not None}
    for alias in aliases:
        value = lookup.get(normalized_header(alias))
        if value is not None and str(value).strip() != "":
            return str(value).strip()
    return ""


def as_float(text: object) -> float | None:
    if text is None:
        return None
    cleaned = str(text).strip().replace("%", "")
    if not cleaned:
        return None
    try:
        value = float(cleaned)
    except ValueError:
        return None
    return value if math.isfinite(value) else None


def as_int(text: object) -> int | None:
    value = as_float(text)
    if value is None:
        return None
    return int(round(value))


def median(values: list[float]) -> float:
    ordered = sorted(values)
    if not ordered:
        return 0.0
    middle = len(ordered) // 2
    if len(ordered) % 2:
        return float(ordered[middle])
    return 0.5 * (ordered[middle - 1] + ordered[middle])


def kendall_tau_b(pairs: list[tuple[float, float]]) -> dict[str, float | int]:
    count = len(pairs)
    if count < 2:
        return {"tau_b": 1.0, "concordant": 0, "discordant": 0,
                "tie_estimate": 0, "tie_reference": 0, "pairs": 0}
    concordant = discordant = tie_estimate = tie_reference = 0
    for i in range(count):
        x_i, y_i = pairs[i]
        for j in range(i + 1, count):
            x_j, y_j = pairs[j]
            delta_x = x_i - x_j
            delta_y = y_i - y_j
            if delta_x == 0.0 and delta_y == 0.0:
                continue
            if delta_x == 0.0:
                tie_estimate += 1
                continue
            if delta_y == 0.0:
                tie_reference += 1
                continue
            if (delta_x > 0.0 and delta_y > 0.0) or (delta_x < 0.0 and delta_y < 0.0):
                concordant += 1
            else:
                discordant += 1
    pair_count = count * (count - 1) // 2
    denominator = math.sqrt(
        (pair_count + tie_estimate) * (pair_count + tie_reference)
    )
    tau = (concordant - discordant) / denominator if denominator else 1.0
    return {"tau_b": tau, "concordant": concordant, "discordant": discordant,
            "tie_estimate": tie_estimate, "tie_reference": tie_reference,
            "pairs": pair_count}


class AcceptanceReport:
    def __init__(self) -> None:
        self.checks: list[dict[str, object]] = []
        self.metrics: dict[str, object] = {}

    def check(self, name: str, ok: bool, detail: str = "", **actual: object) -> bool:
        item: dict[str, object] = {"name": name, "ok": bool(ok), "detail": detail}
        item.update(actual)
        self.checks.append(item)
        return bool(ok)

    def failed(self) -> list[dict[str, object]]:
        return [item for item in self.checks if not item["ok"]]


def classify_category(batch_id: str, category_text: str,
                      estimate_row: dict[str, str], events: list[dict[str, str]]) -> str:
    text = (category_text or "").lower()
    if any(token in text for token in ["late", "burst", "full", "末期", "突然全", "全发芽"]):
        return "late_burst"
    if any(token in text for token in ["interrupt", "gap", "中断", "停测", "续测"]):
        return "interruption"
    if any(token in text for token in ["shift", "scale", "换档", "换档", "档位"]):
        return "scale_shift"
    if any(token in text for token in ["one_day", "one-day", "single", "一日", "一天", "单日"]):
        return "one_day"
    if any(token in text for token in ["zero", "all-zero", "零点", "恒为0", "恒为零"]):
        return "zero"

    batch_events = [event for event in events if event.get("batch_id") == batch_id]
    if estimate_row.get("late_full_germination", "").lower() == "true" or any(
        event.get("event_type") == "late_full_germination" for event in batch_events
    ):
        return "late_burst"
    if estimate_row.get("interruption_count", "0") not in ("0", "", "0.0") or any(
        event.get("event_type") == "observation_interruption" for event in batch_events
    ):
        return "interruption"
    if estimate_row.get("scale_change_count", "0") not in ("0", "", "0.0") or any(
        event.get("event_type") == "sample_scale_change" for event in batch_events
    ):
        return "scale_shift"
    if estimate_row.get("single_observation", "").lower() == "true":
        return "one_day"
    if estimate_row.get("all_zero", "").lower() == "true":
        return "zero"
    if batch_id.startswith("BL"):
        return "late_burst"
    if batch_id.startswith("BI"):
        return "interruption"
    if batch_id.startswith("BS"):
        return "scale_shift"
    if batch_id.startswith("BO"):
        return "one_day"
    if batch_id.startswith("BZ"):
        return "zero"
    return "normal"


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--observations", required=True, type=Path)
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--kernel", type=Path,
                        default=Path(__file__).resolve().parents[1] / "build" / "seedlab-kernel")
    parser.add_argument("--run-kernel", action="store_true",
                        help="Run the kernel before checking the output directory")
    parser.add_argument("--expected-resample", type=Path,
                        help="Optional fixture manifest list; its IDs must be a subset of the output list")
    parser.add_argument("--report", type=Path, help="Write a machine-readable JSON report")
    parser.add_argument("--time-limit", type=float, default=DEFAULT_TIME_LIMIT)
    parser.add_argument("--rss-limit-mib", type=float, default=DEFAULT_RSS_LIMIT_MIB)
    parser.add_argument("--min-observation-days", type=int, default=DEFAULT_MIN_OBSERVATION_DAYS)
    parser.add_argument("--min-total-samples", type=int, default=DEFAULT_MIN_TOTAL_SAMPLES)
    parser.add_argument("--min-median-sample", type=int, default=DEFAULT_MIN_MEDIAN_SAMPLE)
    parser.add_argument("--min-post-shift-days", type=int, default=DEFAULT_MIN_POST_SHIFT_DAYS)
    parser.add_argument("--min-post-shift-samples", type=int, default=DEFAULT_MIN_POST_SHIFT_SAMPLES)
    parser.add_argument("--zero-sparse-sample", type=int, default=DEFAULT_ZERO_SPARSE_SAMPLE)
    return parser.parse_args()


def run_kernel(args: argparse.Namespace, report: AcceptanceReport) -> dict[str, object] | None:
    if not args.run_kernel:
        return None
    if not args.kernel.is_file():
        report.check("kernel_executable", False, f"kernel not found: {args.kernel}")
        return None
    args.output_dir.mkdir(parents=True, exist_ok=True)
    command = [
        str(args.kernel),
        "--observations", str(args.observations),
        "--reference", str(args.reference),
        "--output-dir", str(args.output_dir),
    ]
    started = time.perf_counter()
    completed = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    wall_seconds = time.perf_counter() - started
    rss_kib = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    timing = {
        "wall_seconds": wall_seconds,
        "peak_rss_kib": rss_kib,
        "peak_rss_mib": rss_kib / 1024.0,
        "returncode": completed.returncode,
        "stdout": completed.stdout,
        "stderr": completed.stderr,
    }
    report.metrics["measured_runtime"] = timing
    report.check("kernel_exit_zero", completed.returncode == 0,
                 completed.stderr.strip()[-1000:], returncode=completed.returncode)
    report.check("runtime_limit", wall_seconds <= args.time_limit,
                 f"wall={wall_seconds:.3f}s limit={args.time_limit:.1f}s",
                 actual=wall_seconds, limit=args.time_limit)
    report.check("rss_limit", rss_kib / 1024.0 <= args.rss_limit_mib,
                 f"RSS={rss_kib / 1024.0:.1f}MiB limit={args.rss_limit_mib:.0f}MiB",
                 actual=rss_kib / 1024.0, limit=args.rss_limit_mib)
    return timing


def main() -> int:
    args = parse_args()
    report = AcceptanceReport()
    run_kernel(args, report)

    required_files = ["batch_estimates.csv", "daily_series.csv", "resample_list.csv",
                      "ranking.csv", "events.csv", "summary.json"]
    missing_files = [name for name in required_files if not (args.output_dir / name).is_file()]
    report.check("output_files_present", not missing_files,
                 f"missing={missing_files}", missing=missing_files)
    if missing_files:
        write_report(args, report)
        print("FAIL: required output files are missing", file=sys.stderr)
        return 2

    try:
        observation_rows = read_csv_rows(args.observations)
        reference_rows = read_csv_rows(args.reference)
        estimate_rows = read_csv_rows(args.output_dir / "batch_estimates.csv")
        daily_rows = read_csv_rows(args.output_dir / "daily_series.csv")
        resample_rows = read_csv_rows(args.output_dir / "resample_list.csv")
        ranking_rows = read_csv_rows(args.output_dir / "ranking.csv")
        event_rows = read_csv_rows(args.output_dir / "events.csv")
        summary = json.loads((args.output_dir / "summary.json").read_text(encoding="utf-8"))
    except (OSError, csv.Error, json.JSONDecodeError) as error:
        report.check("inputs_and_outputs_readable", False, repr(error))
        write_report(args, report)
        print(f"FAIL: cannot read inputs/outputs: {error}", file=sys.stderr)
        return 2
    report.check("inputs_and_outputs_readable", True)

    observations: dict[str, list[dict[str, object]]] = defaultdict(list)
    for line_number, row in enumerate(observation_rows, start=2):
        batch_id = field(row, BATCH_ALIASES) or f"__UNKNOWN_LINE_{line_number}"
        count = as_int(field(row, COUNT_ALIASES))
        sample = as_int(field(row, SAMPLE_ALIASES))
        storage_days = as_int(field(row, STORAGE_ALIASES))
        day = as_int(field(row, DAY_ALIASES))
        observations[batch_id].append({
            "line": line_number,
            "count": count if count is not None else -1,
            "sample": sample if sample is not None and sample > 0 else 0,
            "time": storage_days if storage_days is not None else day,
        })

    reference_groups: dict[str, list[float]] = defaultdict(list)
    reference_category: dict[str, str] = {}
    reference_span: dict[str, float] = {}
    for row in reference_rows:
        batch_id = field(row, BATCH_ALIASES)
        value = as_float(field(row, REFERENCE_ALIASES))
        if not batch_id or value is None:
            continue
        if 1.0 < value <= 100.0:
            value /= 100.0
        reference_groups[batch_id].append(min(1.0, max(0.0, value)))
        category = field(row, CATEGORY_ALIASES)
        if category:
            reference_category[batch_id] = category
        span = as_float(field(row, SPAN_ALIASES))
        if span is not None:
            reference_span[batch_id] = span
    references = {batch_id: sum(values) / len(values)
                  for batch_id, values in reference_groups.items()}

    estimates: dict[str, dict[str, str]] = {}
    duplicate_estimate_ids: list[str] = []
    for row in estimate_rows:
        batch_id = row.get("batch_id", "").strip()
        if batch_id in estimates:
            duplicate_estimate_ids.append(batch_id)
        estimates[batch_id] = row

    daily: dict[str, list[dict[str, str]]] = defaultdict(list)
    for row in daily_rows:
        daily[row.get("batch_id", "").strip()].append(row)
    for batch_id in daily:
        daily[batch_id].sort(key=lambda row: as_int(row.get("observation_index")) or 0)

    resample_ids = [row.get("batch_id", "").strip() for row in resample_rows]
    resample_set = set(resample_ids)
    ranking_ids = [row.get("batch_id", "").strip() for row in ranking_rows]

    expected_ids = set(observations) | set(references)
    missing_estimates = sorted(expected_ids - set(estimates))
    extra_estimates = sorted(set(estimates) - expected_ids)
    report.check("all_batches_have_estimates", not missing_estimates and not duplicate_estimate_ids,
                 f"missing={missing_estimates[:10]} extra={extra_estimates[:10]} duplicates={duplicate_estimate_ids[:10]}",
                 batch_count=len(estimates), observation_batch_count=len(observations),
                 reference_batch_count=len(references))

    invalid_intervals: list[str] = []
    for batch_id, row in estimates.items():
        estimate = as_float(row.get("estimate"))
        lower = as_float(row.get("lower"))
        upper = as_float(row.get("upper"))
        if estimate is None or lower is None or upper is None:
            invalid_intervals.append(f"{batch_id}:nonnumeric")
            continue
        if not (0.0 <= estimate <= 1.0 and 0.0 <= lower <= 1.0 and 0.0 <= upper <= 1.0):
            invalid_intervals.append(f"{batch_id}:range")
        if lower > upper + 1e-12 or upper - lower <= 0.0:
            invalid_intervals.append(f"{batch_id}:order_width")
    report.check("estimate_intervals_valid", not invalid_intervals,
                 "; ".join(invalid_intervals[:20]), invalid_count=len(invalid_intervals))

    missing_daily = sorted(batch_id for batch_id in estimates if batch_id not in daily)
    short_daily = []
    for batch_id, rows in observations.items():
        if batch_id in daily and len(daily[batch_id]) != len(rows):
            short_daily.append(f"{batch_id}:{len(daily[batch_id])}/{len(rows)}")
    report.check("daily_series_complete", not missing_daily and not short_daily,
                 f"missing_daily={missing_daily[:10]} count_mismatch={short_daily[:10]}")

    paired = sorted(batch_id for batch_id in references if batch_id in estimates)
    missing_references = sorted(set(observations) - set(references))
    report.check("all_reference_batches_matched", len(paired) == len(references) and not missing_references,
                 f"unmatched_observations_without_reference={missing_references[:10]}",
                 compared=len(paired))

    errors = {batch_id: abs(as_float(estimates[batch_id]["estimate"]) - references[batch_id])
              for batch_id in paired}
    mae = sum(errors.values()) / len(errors) if errors else float("nan")
    report.metrics["mae"] = mae
    report.check("overall_mae", mae <= MAE_LIMIT,
                 f"MAE={mae:.6f} ({mae * 100:.3f}%) limit={MAE_LIMIT * 100:.1f}%",
                 actual=mae, limit=MAE_LIMIT)

    categories = {
        batch_id: classify_category(
            batch_id, reference_category.get(batch_id, ""),
            estimates.get(batch_id, {}), event_rows
        )
        for batch_id in paired
    }
    category_mae: dict[str, float] = {}
    for category in sorted(set(categories.values())):
        ids = [batch_id for batch_id in paired if categories[batch_id] == category]
        value = sum(errors[batch_id] for batch_id in ids) / len(ids)
        category_mae[category] = value
        report.metrics[f"mae_{category}"] = value
    report.check("late_full_germination_mae",
                 category_mae.get("late_burst", 1.0) <= MAE_LIMIT,
                 f"late-burst MAE={category_mae.get('late_burst', float('nan')):.6f}",
                 actual=category_mae.get("late_burst"), limit=MAE_LIMIT,
                 count=sum(1 for b in paired if categories[b] == "late_burst"))
    report.check("interruption_mae",
                 category_mae.get("interruption", 1.0) <= MAE_LIMIT,
                 f"interruption MAE={category_mae.get('interruption', float('nan')):.6f}",
                 actual=category_mae.get("interruption"), limit=MAE_LIMIT,
                 count=sum(1 for b in paired if categories[b] == "interruption"))

    spans: dict[str, int] = {}
    for batch_id in paired:
        span = as_int(estimates[batch_id].get("span_days"))
        if span is None or span < 90:
            span_value = reference_span.get(batch_id)
            span = int(span_value) if span_value is not None and span_value >= 90 else None
        if span is not None:
            spans[batch_id] = span
    if spans:
        short_span = min(spans.values())
        long_span = max(spans.values())
        short_ids = [batch_id for batch_id, span in spans.items() if span == short_span]
        long_ids = [batch_id for batch_id, span in spans.items() if span == long_span]
        mae_short = sum(errors[b] for b in short_ids) / len(short_ids)
        mae_long = sum(errors[b] for b in long_ids) / len(long_ids)
        ratio = mae_long / mae_short if mae_short > 1e-12 else (0.0 if mae_long <= 1e-12 else math.inf)
        report.metrics.update({
            "short_span_days": short_span, "long_span_days": long_span,
            "mae_short_span": mae_short, "mae_long_span": mae_long,
            "span_mae_ratio": ratio,
        })
        report.check("span_mae_no_systematic_growth", ratio <= SPAN_RATIO_LIMIT,
                     f"short={short_span}d MAE={mae_short:.6f}; long={long_span}d MAE={mae_long:.6f}; "
                     f"ratio={ratio:.3f} limit={SPAN_RATIO_LIMIT:.1f}",
                     actual=ratio, limit=SPAN_RATIO_LIMIT)
    else:
        report.check("span_mae_no_systematic_growth", False, "no 90+ day spans found")

    covered = 0
    uncovered: list[str] = []
    for batch_id in paired:
        row = estimates[batch_id]
        lower = as_float(row.get("lower"))
        upper = as_float(row.get("upper"))
        reference = references[batch_id]
        if lower is not None and upper is not None and lower - 1e-12 <= reference <= upper + 1e-12:
            covered += 1
        else:
            uncovered.append(batch_id)
    coverage = covered / len(paired) if paired else 0.0
    report.metrics["coverage"] = coverage
    report.metrics["covered_count"] = covered
    report.check("reference_coverage", coverage >= COVERAGE_LIMIT,
                 f"coverage={covered}/{len(paired)}={coverage:.4f} limit={COVERAGE_LIMIT:.2f}",
                 actual=coverage, limit=COVERAGE_LIMIT, uncovered=uncovered[:20])

    all_pairs = [(as_float(estimates[b]["estimate"]) or 0.0, references[b]) for b in paired]
    tau_all = kendall_tau_b(all_pairs)
    report.metrics["kendall_tau_b_all"] = tau_all["tau_b"]
    report.check("kendall_tau_b_all_batches", tau_all["tau_b"] >= KENDALL_LIMIT,
                 f"tau-b={tau_all['tau_b']:.6f} limit={KENDALL_LIMIT:.2f}",
                 **tau_all)

    long_365_ids = [b for b in paired if spans.get(b) == 365]
    if len(long_365_ids) >= 2:
        tau_365 = kendall_tau_b(
            [(as_float(estimates[b]["estimate"]) or 0.0, references[b]) for b in long_365_ids]
        )
        report.metrics["kendall_tau_b_365d"] = tau_365["tau_b"]
        report.check("kendall_tau_b_365d", tau_365["tau_b"] >= KENDALL_LIMIT,
                     f"365d subset n={len(long_365_ids)} tau-b={tau_365['tau_b']:.6f}",
                     **tau_365)
    mandatory_ranking_ids = [b for b in paired if b.startswith(("BI", "BO")) or
                             categories.get(b) in ("interruption", "one_day")]
    report.check("interruption_and_one_day_in_ranking",
                 len(set(mandatory_ranking_ids)) >= 2 and
                 all(batch_id in ranking_ids for batch_id in mandatory_ranking_ids),
                 f"mandatory_ids={len(set(mandatory_ranking_ids))}")

    ranking_expected = sorted(
        estimates.values(),
        key=lambda row: (-(as_float(row.get("estimate")) or 0.0), row.get("batch_id", ""))
    )
    ranking_expected_ids = [row.get("batch_id", "") for row in ranking_expected]
    rank_values = [as_int(row.get("rank")) for row in ranking_rows]
    ranking_order_ok = (
        ranking_ids == ranking_expected_ids
        and rank_values == list(range(1, len(ranking_rows) + 1))
        and set(ranking_ids) == set(estimates)
    )
    report.check("ranking_order_and_completeness", ranking_order_ok,
                 "ranking must be rank 1..N by descending estimate and deterministic batch id tie-break")

    zero_issues: list[str] = []
    zero_count = 0
    for batch_id, rows in observations.items():
        if not rows or any(int(row["count"]) != 0 for row in rows):
            continue
        zero_count += 1
        sample_sizes = [int(row["sample"]) for row in rows if int(row["sample"]) > 0]
        if not sample_sizes or batch_id not in estimates or batch_id not in daily:
            zero_issues.append(f"{batch_id}:missing_output")
            continue
        min_sample = min(sample_sizes)
        median_sample = median([float(value) for value in sample_sizes])
        total_samples = sum(sample_sizes)
        estimate = as_float(estimates[batch_id].get("estimate")) or 0.0
        lower = as_float(estimates[batch_id].get("lower")) or 0.0
        upper = as_float(estimates[batch_id].get("upper")) or 0.0
        interval_width = max(0.0, upper - lower)
        resolution_band = 1.0 / max(1, min_sample)
        detection_band = 3.0 / max(1.0, median_sample)
        pooled_zero_upper = -math.log(0.05) / max(1, total_samples)
        zero_band = max(resolution_band, detection_band, pooled_zero_upper)
        if estimate > zero_band + 1e-12 or estimate < -1e-12:
            zero_issues.append(
                f"{batch_id}:estimate={estimate:.8f} above zero band={zero_band:.8f} "
                f"(1/min_n={resolution_band:.6f}, 3/median={detection_band:.6f}, "
                f"pooled95={pooled_zero_upper:.8f})"
            )
        series = daily[batch_id]
        series_estimates = [as_float(row.get("estimate")) or 0.0 for row in series]
        endpoint_rise = series_estimates[-1] - series_estimates[0]
        maximum_series_range = max(series_estimates) - min(series_estimates)
        drift_allowance = ZERO_DRIFT_FRACTION * interval_width
        if endpoint_rise > drift_allowance + 1e-12 or maximum_series_range > drift_allowance + 1e-12:
            zero_issues.append(
                f"{batch_id}:drift endpoint={endpoint_rise:.8f} range={maximum_series_range:.8f} "
                f"allowance={drift_allowance:.8f} width={interval_width:.8f}"
            )
    report.metrics["zero_batch_count"] = zero_count
    report.check("zero_batches_band_and_flat_drift", not zero_issues,
                 "; ".join(zero_issues[:20]), issue_count=len(zero_issues), zero_count=zero_count)

    one_day_issues: list[str] = []
    one_day_count = 0
    for batch_id, rows in observations.items():
        if len(rows) != 1:
            continue
        one_day_count += 1
        row = estimates.get(batch_id, {})
        width = (as_float(row.get("upper")) or 0.0) - (as_float(row.get("lower")) or 0.0)
        if width <= 1e-6:
            one_day_issues.append(f"{batch_id}:width={width:.8f}")
    report.metrics["one_day_batch_count"] = one_day_count
    report.check("one_day_intervals_non_degenerate", not one_day_issues,
                 "; ".join(one_day_issues[:20]), count=one_day_count)

    shift_issues: list[str] = []
    shift_event_count = 0
    last_shift_by_batch: dict[str, dict[str, str]] = {}
    for event in event_rows:
        if event.get("event_type") != "sample_scale_change":
            continue
        shift_event_count += 1
        last_shift_by_batch[event["batch_id"]] = event
    shift_events = [event for event in event_rows
                    if event.get("event_type") == "sample_scale_change"]
    for event in shift_events:
        batch_id = event["batch_id"]
        if batch_id not in references or batch_id not in daily:
            shift_issues.append(f"{batch_id}:missing_reference_or_daily")
            continue
        event_index = as_int(event.get("observation_index")) or 0
        series = daily[batch_id]
        if event_index < 2 or event_index > len(series):
            shift_issues.append(f"{batch_id}:bad_shift_index={event_index} len={len(series)}")
            continue
        reference = references[batch_id]
        shift_estimate = as_float(series[event_index - 1].get("estimate")) or 0.0
        previous_estimate = as_float(series[event_index - 2].get("estimate")) or 0.0
        jump = abs(shift_estimate - previous_estimate)
        jump_limit = SHIFT_JUMP_MULTIPLE * reference
        if jump > jump_limit + 1e-12:
            shift_issues.append(f"{batch_id}:jump={jump:.6f} limit={jump_limit:.6f}")
        window = series[event_index - 1:event_index + args.min_post_shift_days]
        window_errors = [abs((as_float(row.get("estimate")) or 0.0) - reference) for row in window]
        if not window_errors or min(window_errors) > SHIFT_RETURN_LIMIT + 1e-12:
            shift_issues.append(
                f"{batch_id}:no_return_within_{args.min_post_shift_days}d "
                f"min_error={min(window_errors) if window_errors else float('nan'):.6f}"
            )
        event_day = as_int(event.get("day"))
        if event_day is None or as_int(event.get("from_sample")) is None or as_int(event.get("to_sample")) is None:
            shift_issues.append(f"{batch_id}:missing_shift_annotation")
    report.metrics["shift_event_count"] = shift_event_count
    report.check("scale_shift_jump_return_and_annotation", not shift_issues,
                 "; ".join(shift_issues[:20]), issue_count=len(shift_issues),
                 shift_batches=len(last_shift_by_batch), shift_events=shift_event_count)

    interruption_annotations = sum(
        1 for event in event_rows if event.get("event_type") == "observation_interruption"
    )
    interruption_batches = {event.get("batch_id") for event in event_rows
                            if event.get("event_type") == "observation_interruption"}
    bad_interruption_events = [
        event for event in event_rows
        if event.get("event_type") == "observation_interruption"
        and (as_int(event.get("gap_days")) is None or as_int(event.get("start_day")) is None
             or as_int(event.get("end_day")) is None)
    ]
    report.check("interruption_annotations_complete",
                 interruption_annotations > 0 and not bad_interruption_events,
                 f"events={interruption_annotations} batches={len(interruption_batches)} "
                 f"bad={len(bad_interruption_events)}")

    flagged = {batch_id for batch_id, row in estimates.items()
               if row.get("needs_sampling", "").strip().lower() == "true"}
    report.check("resample_list_matches_estimate_flags", resample_set == flagged,
                 f"list_only={sorted(resample_set - flagged)[:10]} "
                 f"flagged_missing={sorted(flagged - resample_set)[:10]}")

    one_day_required = {batch_id for batch_id, rows in observations.items() if len(rows) == 1}
    zero_sparse_required = {
        batch_id for batch_id, rows in observations.items()
        if rows and all(int(row["count"]) == 0 for row in rows)
        and median([float(row["sample"]) for row in rows if int(row["sample"]) > 0])
        < args.zero_sparse_sample
    }
    shift_under_required: set[str] = set()
    policy_needs = set(one_day_required) | set(zero_sparse_required)
    for batch_id, event in last_shift_by_batch.items():
        index = as_int(event.get("observation_index")) or 0
        series = daily.get(batch_id, [])
        post_rows = series[index - 1:] if index >= 1 else []
        post_days = len(post_rows)
        post_samples = sum(as_int(row.get("sample_size")) or 0 for row in post_rows)
        if post_days < args.min_post_shift_days or post_samples < args.min_post_shift_samples:
            shift_under_required.add(batch_id)
    mandatory_resample = one_day_required | zero_sparse_required | shift_under_required
    missing_resample = sorted(mandatory_resample - resample_set)
    report.check("resample_covers_mandatory_classes", not missing_resample,
                 f"missing={missing_resample[:20]}",
                 one_day=len(one_day_required), zero_sparse=len(zero_sparse_required),
                 shift_under=len(shift_under_required))

    for batch_id, rows in observations.items():
        if batch_id not in estimates:
            continue
        row = estimates[batch_id]
        observation_count = len(rows)
        total_samples = sum(int(item["sample"]) for item in rows)
        median_sample = median([float(item["sample"]) for item in rows if int(item["sample"]) > 0])
        all_zero = all(int(item["count"]) == 0 for item in rows)
        if observation_count == 1:
            policy_needs.add(batch_id)
        if all_zero and median_sample < args.zero_sparse_sample:
            policy_needs.add(batch_id)
        if batch_id in shift_under_required:
            policy_needs.add(batch_id)
        if observation_count < args.min_observation_days and observation_count != 1:
            policy_needs.add(batch_id)
        if total_samples < args.min_total_samples:
            policy_needs.add(batch_id)
    unexpected_resample = sorted(resample_set - policy_needs)
    missing_policy_resample = sorted(policy_needs - resample_set)
    report.check("resample_list_matches_documented_policy",
                 not unexpected_resample and not missing_policy_resample,
                 f"unexpected={unexpected_resample[:20]} missing={missing_policy_resample[:20]} "
                 f"policy_count={len(policy_needs)} list_count={len(resample_set)}")

    if args.expected_resample and args.expected_resample.is_file():
        expected = {
            line.strip() for line in args.expected_resample.read_text(encoding="utf-8").splitlines()
            if line.strip() and not line.strip().startswith("#")
        }
        missing_expected = sorted(expected - resample_set)
        report.check("fixture_expected_resample_subset", not missing_expected,
                     f"expected={len(expected)} missing={missing_expected[:30]}")

    summary_runtime = summary.get("elapsed_seconds")
    summary_rss_mib = summary.get("peak_rss_mib")
    if args.run_kernel:
        pass
    elif summary_runtime is not None and summary_rss_mib is not None:
        report.metrics["summary_runtime"] = {
            "elapsed_seconds": summary_runtime,
            "peak_rss_mib": summary_rss_mib,
        }
        report.check("summary_runtime_limit", summary_runtime <= args.time_limit,
                      f"summary elapsed={summary_runtime:.3f}s limit={args.time_limit:.1f}s")
        report.check("summary_rss_limit", summary_rss_mib <= args.rss_limit_mib,
                      f"summary RSS={summary_rss_mib:.1f}MiB limit={args.rss_limit_mib:.0f}MiB")

    report.metrics["check_count"] = len(report.checks)
    report.metrics["failed_count"] = len(report.failed())
    write_report(args, report)
    print_human_report(args, report)
    return 1 if report.failed() else 0


def write_report(args: argparse.Namespace, report: AcceptanceReport) -> None:
    if not args.report:
        return
    args.report.parent.mkdir(parents=True, exist_ok=True)
    payload = {"ok": not report.failed(), "metrics": report.metrics, "checks": report.checks}
    args.report.write_text(json.dumps(payload, ensure_ascii=False, indent=2, sort_keys=False) + "\n",
                           encoding="utf-8")


def print_human_report(args: argparse.Namespace, report: AcceptanceReport) -> None:
    print("Seedlab acceptance report")
    print(f"  observations: {args.observations}")
    print(f"  reference:     {args.reference}")
    print(f"  output:        {args.output_dir}")
    metrics = report.metrics
    for key in ["mae", "coverage", "kendall_tau_b_all", "kendall_tau_b_365d",
                "mae_late_burst", "mae_interruption", "span_mae_ratio",
                "zero_batch_count", "one_day_batch_count", "shift_event_count"]:
        if key in metrics:
            print(f"  {key}: {metrics[key]}")
    runtime = metrics.get("measured_runtime") or metrics.get("summary_runtime")
    if runtime:
        print(f"  runtime/resources: {json.dumps(runtime, ensure_ascii=False)}")
    print(f"  checks: {len(report.checks)} passed, {len(report.failed())} failed")
    for item in report.checks:
        marker = "PASS" if item["ok"] else "FAIL"
        print(f"[{marker}] {item['name']}: {item['detail']}")
    if report.failed():
        print("ACCEPTANCE FAILED", file=sys.stderr)
    else:
        print("ACCEPTANCE PASSED")


if __name__ == "__main__":
    raise SystemExit(main())
