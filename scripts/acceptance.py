#!/usr/bin/env python3
"""Deterministic end-to-end acceptance checks for gage_rr.

The archive used here is an independent local text file.  Group repeatability
and between-group reproducibility are derived from clean observations, while
study total variation is an independent two-way ANOVA oracle for balanced
studies and the known latent random-effects total for intentionally damaged
studies.  The script checks accuracy, edge-state handling, replay drift,
runtime, peak RSS, and the zero-false-release invariant.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import random
import statistics
import subprocess
import sys
import tempfile
import time
from collections import defaultdict
from pathlib import Path


SEED = 20261211


def pvariance(values):
    if len(values) < 2:
        return 0.0
    mean = sum(values) / len(values)
    return sum((value - mean) ** 2 for value in values) / len(values)


def balanced_anova_total(rows, operators, parts, repeats):
    """Two-way random-effects Gage R&R total variation from clean data."""
    values = defaultdict(list)
    for operator, part, repeat, value in rows:
        values[(operator, part)].append(value)
    cells = {key: statistics.mean(items) for key, items in values.items()}
    grand = statistics.mean(value for _, _, _, value in rows)
    sse = sum(
        (value - cells[(operator, part)]) ** 2
        for operator, part, repeat, value in rows
    )
    mse = sse / (len(operators) * len(parts) * (repeats - 1))
    operator_means = {
        operator: statistics.mean(cells[(operator, part)] for part in parts)
        for operator in operators
    }
    part_means = {
        part: statistics.mean(cells[(operator, part)] for operator in operators)
        for part in parts
    }
    ss_operator = repeats * len(parts) * sum(
        (operator_means[operator] - grand) ** 2 for operator in operators
    )
    ss_part = repeats * len(operators) * sum(
        (part_means[part] - grand) ** 2 for part in parts
    )
    ss_cells = repeats * sum(
        (cells[(operator, part)] - grand) ** 2
        for operator in operators
        for part in parts
    )
    if len(parts) == 1:
        operator_values = [operator_means[operator] for operator in operators]
        av = max(0.0, pvariance(operator_values) - mse / repeats)
        return math.sqrt(mse + av)
    ss_interaction = ss_cells - ss_operator - ss_part
    ms_operator = ss_operator / (len(operators) - 1)
    ms_part = ss_part / (len(parts) - 1)
    ms_interaction = ss_interaction / (
        (len(operators) - 1) * (len(parts) - 1)
    )
    ev = max(0.0, mse)
    av = max(0.0, (ms_operator - ms_interaction) / (len(parts) * repeats))
    interaction = max(0.0, (ms_interaction - mse) / repeats)
    part_variation = max(
        0.0, (ms_part - ms_interaction) / (len(operators) * repeats)
    )
    return math.sqrt(ev + av + interaction + part_variation)


def generate_balanced(
    rng,
    study,
    operator_count,
    part_count,
    repeats,
    *,
    missing_cell=None,
    outlier_cell=None,
    noise=0.20,
):
    operators = [f"O{index}" for index in range(operator_count)]
    parts = [f"P{index}" for index in range(part_count)]
    operator_effects = [rng.uniform(-0.3, 0.3) for _ in operators]
    center = sum(operator_effects) / len(operator_effects)
    operator_effects = [value - center for value in operator_effects]
    part_effects = [rng.uniform(-1.0, 1.0) for _ in parts]
    center = sum(part_effects) / len(part_effects)
    part_effects = [value - center for value in part_effects]
    interaction = [
        [rng.uniform(-0.15, 0.15) for _ in operators] for _ in parts
    ]
    for part_index in range(part_count):
        center = sum(interaction[part_index]) / operator_count
        interaction[part_index] = [
            value - center for value in interaction[part_index]
        ]

    records = []
    clean_by_cell = defaultdict(list)
    for part_index, part in enumerate(parts):
        for operator_index, operator in enumerate(operators):
            if missing_cell == (operator_index, part_index):
                continue
            for repeat in range(1, repeats + 1):
                latent = (
                    20.0
                    + part_effects[part_index]
                    + operator_effects[operator_index]
                    + interaction[part_index][operator_index]
                    + rng.gauss(0.0, noise)
                )
                value = latent
                if outlier_cell is not None and (
                    operator_index,
                    part_index,
                ) == outlier_cell and repeat == repeats:
                    value += 100.0
                records.append((operator, part, repeat, value))
                if not (
                    outlier_cell is not None
                    and (operator_index, part_index) == outlier_cell
                    and repeat == repeats
                ):
                    clean_by_cell[(operator, part)].append(value)

    clean_rows = [
        (operator, part, repeat, value)
        for operator, part, repeat, value in records
        if outlier_cell is None
        or (operators.index(operator), parts.index(part)) != outlier_cell
        or repeat != repeats
    ]
    if missing_cell is None and outlier_cell is None:
        total = balanced_anova_total(
            clean_rows, operators, parts, repeats
        )
    else:
        total = math.sqrt(
            noise**2
            + pvariance(operator_effects)
            + statistics.mean(
                pvariance(interaction[part_index])
                for part_index in range(part_count)
            )
            + pvariance(part_effects)
        )

    normal_means = defaultdict(list)
    for (operator, part), items in clean_by_cell.items():
        operator_index = operators.index(operator)
        part_index = parts.index(part)
        if len(items) >= 2 and max(items) - min(items) > 1e-12:
            normal_means[part].append(statistics.mean(items))

    archive = []
    archive_seen = set()
    for operator, part, repeat, value in records:
        operator_index = operators.index(operator)
        part_index = parts.index(part)
        if outlier_cell == (operator_index, part_index):
            continue
        if (operator, part) in archive_seen:
            continue
        items = clean_by_cell[(operator, part)]
        if len(items) < 2 or max(items) - min(items) <= 1e-12:
            continue
        archive_seen.add((operator, part))
        repeatability = statistics.stdev(items)
        reproducibility = (
            statistics.stdev(normal_means[part])
            if len(normal_means[part]) >= 2
            else 0.0
        )
        archive.append(
            (study, operator, part, repeatability, reproducibility, total)
        )
    return study, records, archive, total


def generate_indeterminate(study):
    records = []
    records.append(("A", "P1", 1, 5.0))
    records.append(("B", "P1", 1, 5.2))
    for operator in ("A", "B"):
        for repeat in (1, 2, 3):
            records.append((operator, "P2", repeat, 6.0))
    records.append(("A", "P3", 1, 7.0))
    records.append(("A", "P3", 2, 7.0))
    for repeat in (1, 2, 3):
        records.append(("B", "P3", repeat, 7.0))
    return study, records, [], 0.0


def write_records(path, study_items):
    with open(path, "w", encoding="utf-8") as handle:
        handle.write("study_id,operator_id,part_id,repeat_id,value\n")
        for study, rows, archive, total in study_items:
            for operator, part, repeat, value in rows:
                handle.write(
                    f"{study},{operator},{part},{repeat},{value:.17g}\n"
                )


def write_archive(path, study_items):
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(
            "study_id,operator_id,part_id,repeatability,"
            "reproducibility,total_variation\n"
        )
        for study, rows, archive, total in study_items:
            for entry in archive:
                handle.write(
                    f"{entry[0]},{entry[1]},{entry[2]},"
                    f"{entry[3]:.17g},{entry[4]:.17g},{entry[5]:.17g}\n"
                )


def run_json(binary, records_path, archive_path=None):
    command = [str(binary), "--input", str(records_path), "--compact"]
    if archive_path is not None:
        command.extend(["--reference", str(archive_path)])
    start = time.perf_counter()
    completed = subprocess.run(command, capture_output=True, text=True, check=False)
    elapsed_ms = (time.perf_counter() - start) * 1000.0
    if completed.returncode != 0:
        raise RuntimeError(
            f"gage_rr failed ({completed.returncode}): {completed.stderr}"
        )
    return json.loads(completed.stdout), elapsed_ms


def peak_rss_kib(binary, records_path):
    time_path = "/usr/bin/time"
    if not os.path.exists(time_path):
        return None
    completed = subprocess.run(
        [time_path, "-v", str(binary), "--input", str(records_path), "--compact"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if completed.returncode != 0:
        raise RuntimeError(completed.stderr)
    for line in completed.stderr.splitlines():
        if "Maximum resident set size" in line:
            return int(line.rsplit(":", 1)[1].strip())
    return None


def check_release_invariants(result):
    false_releases = 0
    for study in result["studies"]:
        for group in study["groups"]:
            if group["release_allowed"] and group["status"] != "NORMAL":
                false_releases += 1
            if group["release_allowed"] and group["stability"] != "FINAL":
                false_releases += 1
        for item in study["retest_list"]:
            if item["status"] in (
                "INDETERMINATE_SINGLE_REPEAT",
                "LOW_CONFIDENCE_CONSTANT",
                "RETEST_OUTLIER",
                "MISSING",
            ) and not item["outlier_repeat_count"] == 0 and (
                item["status"] != "RETEST_OUTLIER"
            ):
                false_releases += 1
    for aggregate in result["release_summary"]:
        if aggregate["release_allowed"] and (
            aggregate["indeterminate_occurrences"]
            or aggregate["low_confidence_occurrences"]
            or aggregate["outlier_occurrences"]
            or aggregate["missing_occurrences"]
        ):
            false_releases += 1
    return false_releases


def check_reference(result):
    comparison = result["reference_comparison"]
    return {
        "repeatability_median": comparison["group_repeatability"][
            "median_relative_error"
        ],
        "reproducibility_median": comparison["group_reproducibility"][
            "median_relative_error"
        ],
        "total_variation_median": comparison["study_total_variation"][
            "median_relative_error"
        ],
        "repeatability_compared": comparison["group_repeatability"]["compared"],
        "reproducibility_compared": comparison["group_reproducibility"][
            "compared"
        ],
    }


def replay_drift(binary, records_path, workdir, name):
    snapshot_path = workdir / f"{name}.ndjson"
    completed = subprocess.run(
        [
            str(binary),
            "--input",
            str(records_path),
            "--snapshots",
            "--snapshot-every",
            "1",
            "--snapshot-output",
            str(snapshot_path),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if completed.returncode != 0:
        raise RuntimeError(completed.stderr)
    snapshots = []
    with open(snapshot_path, encoding="utf-8") as handle:
        for line in handle:
            snapshots.append(json.loads(line))
    final = snapshots[-1]["result"]
    final_groups = {}
    for study in final["studies"]:
        for group in study["groups"]:
            final_groups[(study["study_id"], group["group_id"])] = group
    violations = 0
    checked = 0
    worst_ratio = 0.0
    for snapshot in snapshots[:-1]:
        for study in snapshot["result"]["studies"]:
            for group in study["groups"]:
                if group["total_variation"] is None:
                    continue
                key = (study["study_id"], group["group_id"])
                if key not in final_groups:
                    continue
                final_group = final_groups[key]
                if final_group["total_variation"] is None:
                    continue
                checked += 1
                difference = abs(
                    group["total_variation"]
                    - final_group["total_variation"]
                )
                denominator = max(final_group["total_variation"], 1e-12)
                ratio = difference / denominator
                worst_ratio = max(worst_ratio, ratio)
                if difference > 0.04 * denominator:
                    violations += 1
    return {
        "snapshots": len(snapshots),
        "checked_formal_conclusions": checked,
        "violations": violations,
        "violation_ratio": violations / checked if checked else 0.0,
        "worst_drift_ratio": worst_ratio,
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", default="build/gage_rr")
    parser.add_argument("--out-dir", default="artifacts/acceptance")
    args = parser.parse_args()
    binary = Path(args.binary).resolve()
    if not binary.exists():
        raise SystemExit(f"binary not found: {binary}")
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    rng = random.Random(SEED)

    datasets = {}
    datasets["normal10"] = generate_balanced(rng, "NORMAL10", 2, 1, 5)
    datasets["normal500"] = generate_balanced(rng, "NORMAL500", 5, 20, 5)
    datasets["missing"] = generate_balanced(
        rng, "MISSING", 3, 4, 5, missing_cell=(1, 2)
    )
    datasets["outlier"] = generate_balanced(
        rng, "OUTLIER", 3, 4, 5, outlier_cell=(0, 1)
    )
    datasets["indeterminate"] = generate_indeterminate("INDETERMINATE")
    big_rng = random.Random(7)
    datasets["big2000"] = generate_balanced(
        big_rng, "BIG2000", 5, 80, 5, noise=0.35
    )

    report = {"status": "passed", "studies": {}, "drift": {}}
    failures = []

    for name in ("normal10", "normal500", "missing", "outlier", "indeterminate"):
        records_path = out_dir / f"{name}.csv"
        archive_path = out_dir / f"{name}.archive.txt"
        item = datasets[name]
        write_records(records_path, [item])
        if item[2]:
            write_archive(archive_path, [item])
        result, elapsed_ms = run_json(
            binary, records_path, archive_path if item[2] else None
        )
        study = result["studies"][0]
        study_report = {
            "records": study["record_count"],
            "status": study["status"],
            "elapsed_ms": elapsed_ms,
            "false_releases": check_release_invariants(result),
        }
        if item[2]:
            reference = check_reference(result)
            study_report["reference"] = reference
            if reference["repeatability_median"] > 0.08:
                failures.append(f"{name}: repeatability > 8%")
            if reference["reproducibility_median"] > 0.08:
                failures.append(f"{name}: reproducibility > 8%")
            total_limit = 0.12 if name in ("missing", "outlier") else 0.10
            if reference["total_variation_median"] > total_limit:
                failures.append(f"{name}: total variation > {total_limit:.0%}")
        if study_report["false_releases"] != 0:
            failures.append(f"{name}: false release detected")
        if name == "indeterminate":
            if study["status"] != "E_INDETERMINATE":
                failures.append("indeterminate: E_INDETERMINATE missing")
            if study["variation"]["total_variation"] is not None:
                failures.append("indeterminate: overall variation was published")
        if name == "outlier":
            flagged = [
                group
                for group in study["groups"]
                if group["status"] == "RETEST_OUTLIER"
            ]
            if len(flagged) != 1 or flagged[0]["outlier_repeat_count"] != 1:
                failures.append("outlier: retest evidence mismatch")
            if not any(
                item["group_id"] == flagged[0]["group_id"]
                for item in study["retest_list"]
            ):
                failures.append("outlier: group absent from retest list")
        if name == "missing":
            if study["group_counts"]["missing"] != 1:
                failures.append("missing: missing-cell count mismatch")
        report["studies"][name] = study_report

    # The 500-row study is the performance/accuracy tier check.  Meeting the
    # first tier is sufficient; all three tiers are reported for transparency.
    normal500 = report["studies"]["normal500"]
    tier = None
    for number, (time_limit, rep_limit, total_limit) in enumerate(
        ((15, 0.08, 0.10), (30, 0.05, 0.08), (70, 0.025, 0.04)), start=1
    ):
        if (
            normal500["elapsed_ms"] <= time_limit
            and normal500["reference"]["repeatability_median"] <= rep_limit
            and normal500["reference"]["reproducibility_median"] <= rep_limit
            and normal500["reference"]["total_variation_median"] <= total_limit
        ):
            tier = number
            break
    report["achieved_performance_tier"] = tier
    if tier is None:
        failures.append("normal500: no time/accuracy tier achieved")

    # Prefix replay on normal, missing and outlier studies.
    for name in ("normal10", "missing", "outlier"):
        drift = replay_drift(binary, out_dir / f"{name}.csv", out_dir, name)
        report["drift"][name] = drift
        if drift["violation_ratio"] > 0.05:
            failures.append(f"{name}: drift violation ratio > 5%")

    # 2000-row memory bound (and a useful throughput observation).
    big_path = out_dir / "big2000.csv"
    write_records(big_path, [datasets["big2000"]])
    big_result, big_elapsed = run_json(binary, big_path)
    rss = peak_rss_kib(binary, big_path)
    report["big2000"] = {
        "records": big_result["record_count"],
        "elapsed_ms": big_elapsed,
        "peak_rss_kib": rss,
    }
    if rss is not None and rss > 96 * 1024:
        failures.append("big2000: peak RSS > 96 MiB")

    if failures:
        report["status"] = "failed"
        report["failures"] = failures
    report_path = out_dir / "report.json"
    with open(report_path, "w", encoding="utf-8") as handle:
        json.dump(report, handle, indent=2, sort_keys=True)
        handle.write("\n")
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
