#!/usr/bin/env python3
"""End-to-end acceptance checks for the cosmic-rate ledger."""

from __future__ import annotations

import argparse
import csv
import json
import math
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path


def run(command: list[str]) -> str:
    completed = subprocess.run(command, text=True, capture_output=True)
    if completed.returncode != 0:
        raise RuntimeError(
            "command failed (%s):\n%s\n%s"
            % (completed.returncode, " ".join(command), completed.stdout + completed.stderr)
        )
    return completed.stdout


def make_case(work: Path, name: str, binary: Path, events: int, windows: int,
              length: float, unit_mode: str, seed: int) -> dict:
    root = work / name
    root.mkdir(parents=True, exist_ok=True)
    run([
        sys.executable, str(Path(__file__).with_name("generate_ledger.py")),
        "--out", str(root), "--events", str(events), "--windows", str(windows),
        "--window-seconds", str(length), "--unit-mode", unit_mode, "--seed", str(seed),
    ])
    run([
        sys.executable, str(Path(__file__).with_name("make_reference.py")),
        "--windows", str(root / "windows.csv"), "--events", str(root / "events.csv"),
        "--out", str(root / "reference.csv"),
    ])
    run([
        str(binary), "--windows", str(root / "windows.csv"),
        "--events", str(root / "events.csv"), "--reference", str(root / "reference.csv"),
        "--out", str(root / "out"), "--quiet",
    ])
    with (root / "out" / "report.json").open(encoding="utf-8") as handle:
        report = json.load(handle)
    report["_root"] = str(root)
    return report


def parse_time(value: str) -> float | None:
    text = value.strip()
    if not text:
        return None
    try:
        return float(text)
    except ValueError:
        return None


def missing_flag(value: str) -> bool:
    text = value.strip().lower()
    tokens = (
        "missing", "manual", "缺测", "人工", "invalid", "bad", "fail",
        "unusable", "maintenance", "void", "lost", "不可用", "无效", "异常",
    )
    return any(token in text for token in tokens)


def raw_unit_seconds(row: dict) -> float:
    number = float(row["window_length"])
    unit = row.get("length_unit", "").strip().lower()
    if "min" in unit or unit == "m" or "分" in unit:
        return number * 60.0
    return number


def read_windows(path: Path) -> list[dict]:
    with path.open(newline="", encoding="utf-8") as handle:
        return list(csv.DictReader(handle))


def expected_unusable(rows: list[dict]) -> tuple[Counter, set[str]]:
    counts: Counter = Counter()
    ids: set[str] = set()
    for row in rows:
        start = parse_time(row["start_time"])
        end = parse_time(row["end_time"])
        missing = missing_flag(row.get("weather_flag", ""))
        truncated = (
            start is not None and end is not None and
            (abs(start - round(start)) > 1e-9 or abs(end - round(end)) > 1e-9)
        )
        if missing:
            counts["MISSING_OR_MANUAL_FLAG"] += 1
            ids.add(row["window_id"])
        elif truncated:
            counts["SUBSECOND_TRUNCATION"] += 1
            ids.add(row["window_id"])
    return counts, ids


def required_period_notes(rows: list[dict]) -> set[str]:
    grouped: defaultdict[str, list[dict]] = defaultdict(list)
    for row in rows:
        grouped[row["period_id"]].append(row)
    required: set[str] = set()
    for period, windows in grouped.items():
        intervals = []
        units = []
        mismatch = False
        for row in windows:
            start = parse_time(row["start_time"])
            end = parse_time(row["end_time"])
            if start is not None and end is not None and end > start:
                intervals.append((start, end))
                declared = raw_unit_seconds(row)
                if abs(declared - (end - start)) / max(end - start, 1e-12) > 0.01:
                    mismatch = True
            unit = row.get("length_unit", "").strip().lower()
            units.append("min" if ("min" in unit or unit == "m") else "sec")
        overlap = False
        intervals.sort()
        end = -math.inf
        for start, stop in intervals:
            if start < end - 1e-12:
                overlap = True
                break
            end = max(end, stop)
        mixed = len(set(units)) > 1
        if overlap or mixed or mismatch:
            required.add(period)
    return required


def rank_mismatch(root: Path) -> int:
    reference: dict[str, float] = {}
    with (root / "reference.csv").open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            if row["estimable"].strip() == "1":
                reference[row["window_id"]] = float(row["reference_event_rate"])
    observed: dict[str, float] = {}
    with (root / "out" / "window_results.csv").open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            if row["estimable"].strip() == "1":
                observed[row["window_id"]] = float(row["event_rate_hz"])
    common = set(reference) & set(observed)
    expected = sorted(common, key=lambda key: (-reference[key], key))
    actual = sorted(common, key=lambda key: (-observed[key], key))
    return sum(1 for a, b in zip(expected, actual) if a != b)


def check_case(report: dict, root: Path) -> dict:
    failures: list[str] = []
    windows = read_windows(root / "windows.csv")

    accounting = report["accounting"]
    if accounting["missing_assignments"] != 0 or accounting["duplicate_assignments"] != 0:
        failures.append("event ownership has missing or duplicate assignments")
    if accounting["assigned_events"] != accounting["input_events"]:
        failures.append("assigned event count differs from input event count")

    comparison = report["reference_comparison"]
    if comparison["within_1pct_ratio"] < 0.97 - 1e-12:
        failures.append("reference within-1% ratio is below 97%")
    if comparison["over_5pct"] != 0 or comparison["missing_reference"] != 0:
        failures.append("reference has windows beyond the hard threshold or missing rows")

    for window in report["windows"]:
        if window["zero_event_window"] or window["one_event_window"]:
            if not window["estimable"] or not math.isfinite(window["rate_ci_high_hz"]):
                failures.append("zero/one-event window lacks an explicit interval")
                break
    if report["window_summary"]["zero_event"] == 0 or report["window_summary"]["one_event"] == 0:
        failures.append("fixture did not exercise zero/one-event windows")

    reasons, expected_ids = expected_unusable(windows)
    remediation_rows: list[dict] = []
    with (root / "out" / "remediation_windows.csv").open(newline="", encoding="utf-8") as handle:
        remediation_rows = list(csv.DictReader(handle))
    remediation_ids = [row["window_id"] for row in remediation_rows]
    if len(remediation_ids) != len(set(remediation_ids)):
        failures.append("remediation list repeats a window")
    if set(remediation_ids) != expected_ids:
        failures.append("remediation list does not cover all unusable windows")
    observed_reasons = Counter(row["reason_code"] for row in remediation_rows)
    for reason, count in reasons.items():
        if observed_reasons.get(reason, 0) != count:
            failures.append(f"remediation count mismatch for {reason}")

    reports_by_period = {period["period_id"]: period for period in report["periods"]}
    required = required_period_notes(windows)
    missing_notes = [
        period for period in required
        if period not in reports_by_period or not reports_by_period[period]["explanation"]
    ]
    if missing_notes:
        failures.append("overlap/unit periods lack an exposure narrative")

    isolated = [window for window in report["windows"] if window["isolated"]]
    if not isolated:
        failures.append("extreme window was not isolated")
    if any(not window["isolation_conclusion"] for window in isolated):
        failures.append("isolated window has no explicit conclusion")
    if report["batch_summary"]["max_relative_change_after_single_window_removal"] > 0.05 + 1e-12:
        failures.append("single-window removal changes headline rate by more than 5%")

    mismatch = rank_mismatch(root)
    if mismatch > 3:
        failures.append(f"rank mismatch {mismatch} exceeds 3")

    if not report["business_checks"]["all_core_checks"]:
        failures.append("one or more core business checks failed")
    if not report["performance"]["passed"]:
        failures.append("performance/memory pair not satisfied")

    return {
        "root": str(root),
        "windows": len(windows),
        "events": accounting["input_events"],
        "reference_within_1pct_ratio": comparison["within_1pct_ratio"],
        "over_5pct": comparison["over_5pct"],
        "zero_event": report["window_summary"]["zero_event"],
        "one_event": report["window_summary"]["one_event"],
        "unusable": report["window_summary"]["unusable"],
        "isolated": report["window_summary"]["isolated"],
        "rank_mismatch": mismatch,
        "elapsed_seconds": report["performance"]["elapsed_seconds"],
        "peak_rss_mib": report["performance"]["peak_rss_mib"],
        "failures": failures,
    }


def compare_scaling(a: dict, b: dict) -> dict:
    periods_a = {p["period_id"]: p for p in a["periods"]}
    periods_b = {p["period_id"]: p for p in b["periods"]}
    isolated_periods = {
        window["period_id"] for window in a["windows"] if window["isolated"]
    } | {
        window["period_id"] for window in b["windows"] if window["isolated"]
    }
    common = sorted(set(periods_a) & set(periods_b))
    max_change = 0.0
    compared = 0
    for period_id in common:
        if period_id in isolated_periods:
            continue
        pa, pb = periods_a[period_id], periods_b[period_id]
        if min(pa["rate_events"], pb["rate_events"]) < 100:
            continue
        ra = pa["merged_event_rate_hz"]
        rb = pb["merged_event_rate_hz"]
        change = abs(ra - rb) / max(abs(ra), abs(rb), 1e-12)
        max_change = max(max_change, change)
        compared += 1
    return {"compared_periods": compared, "max_relative_change": max_change}


def scaled_event_budget(base_events: int, factor: int = 5) -> int:
    """Scale the normal-event budget while preserving fixed edge-case overhead."""
    one_events = 2
    outlier_base = max(2000, base_events // 100)
    normal_scaled = factor * (base_events - one_events - outlier_base) + one_events
    immediate = normal_scaled + max(2000, normal_scaled // 100)
    if immediate < 200_000:
        return immediate
    return math.ceil(normal_scaled * 100 / 99)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--events", type=int, default=20000)
    parser.add_argument("--windows", type=int, default=180)
    parser.add_argument("--full", action="store_true")
    args = parser.parse_args()

    if args.full:
        args.events = 1_500_000
        args.windows = 12_000

    binary = Path(args.binary).resolve()
    work = Path(args.work).resolve()
    work.mkdir(parents=True, exist_ok=True)

    base = make_case(work, "base-60-mixed", binary, args.events, args.windows,
                     60.0, "mixed", 20261212)
    base_result = check_case(base, Path(base["_root"]))

    scale_base_events = 300_000 if args.full else args.events
    scale_300_events = min(scaled_event_budget(scale_base_events), 1_500_000)
    scale_60 = make_case(work, "scale-60-sec", binary, scale_base_events, args.windows,
                         60.0, "sec", 20261212)
    scale_300 = make_case(work, "scale-300-min", binary, scale_300_events, args.windows,
                          300.0, "min", 20261212)
    scaling = compare_scaling(scale_60, scale_300)
    scale_failures: list[str] = []
    if scaling["compared_periods"] < 2:
        scale_failures.append("not enough comparable periods for scaling check")
    if scaling["max_relative_change"] > 0.04 + 1e-12:
        scale_failures.append("60s/300s merged event-rate change exceeds 4%")
    rank60 = rank_mismatch(Path(scale_60["_root"]))
    rank300 = rank_mismatch(Path(scale_300["_root"]))
    if rank60 > 3 or rank300 > 3:
        scale_failures.append("scaled run rank mismatch exceeds 3")

    result = {
        "base": base_result,
        "scaling": scaling,
        "rank_mismatch_60s": rank60,
        "rank_mismatch_300s": rank300,
        "failures": base_result["failures"] + scale_failures,
    }
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0 if not result["failures"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
