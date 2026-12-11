#!/usr/bin/env python3
"""End-to-end acceptance check using a deterministic synthetic capture corpus."""

from __future__ import annotations

import csv
import datetime as dt
import json
import math
import os
import random
import resource
import subprocess
import sys
import time
from pathlib import Path


def make_dataset(path: Path, target_rows: int, batches: int, seed: int) -> dict:
    rng = random.Random(seed)
    path.mkdir(parents=True, exist_ok=True)
    records_path = path / "records.csv"
    archive_path = path / "archive.csv"
    conclusions_path = path / "conclusions.csv"

    marked_per_batch = max(24, int(target_rows * 0.60 / batches))
    batch_q: dict[str, float] = {}
    batch_metrics: dict[str, dict] = {}
    for b in range(batches):
        batch_id = f"B{b + 1:04d}"
        if b % 67 == 0:
            q = 0.0
        elif b % 83 == 0:
            q = 0.0015
        else:
            q = rng.choice([0.020, 0.035, 0.055, 0.080, 0.120])
        batch_q[batch_id] = q

    expected_exclusions = {
        "missing_effort": 0,
        "low_effort": 0,
        "duplicate_same_day": 0,
        "invalid_status": 0,
    }
    expected_exclusions_by_batch: dict[str, dict[str, int]] = {}
    archive_rows = []
    valid_events = 0
    total_rows = 0
    observed_cache: dict[str, list[list[int]]] = {}

    with records_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(
            [
                "ring_id",
                "batch_id",
                "first_mark_date",
                "round_date",
                "effort",
                "status",
            ]
        )
        for b in range(batches):
            batch_id = f"B{b + 1:04d}"
            first_date = dt.date(2025, 4, 1) + dt.timedelta(days=b % 9)
            first_mark = first_date.isoformat()
            marked = marked_per_batch
            rounds = 1 + (b % 24)
            round_efforts = []
            for r in range(rounds):
                round_date = (first_date + dt.timedelta(days=2 + 3 * r)).isoformat()
                effort = 8.0 * math.exp(rng.gauss(0.0, 0.55))
                if (b + r) % 97 == 0:
                    effort *= 90.0
                elif (b + r) % 61 == 0:
                    effort *= 0.15
                round_efforts.append((round_date, effort))

            per_round_counts = [0] * rounds
            captured_by_round: list[list[int]] = [[] for _ in range(rounds)]
            cumulative_hazard = 0.0
            for individual in range(marked):
                ring = f"R{b:04d}-{individual:06d}"
                total_rows += 1
                writer.writerow([ring, batch_id, first_mark, "", "", "marked"])
                for r, (_, effort) in enumerate(round_efforts):
                    hazard = batch_q[batch_id] * effort / 8.0
                    probability = 1.0 - math.exp(-hazard)
                    cumulative_hazard += hazard
                    if rng.random() >= probability:
                        continue
                    round_date, used_effort = round_efforts[r]
                    effort_text = f"{used_effort:.6f}"
                    status = "recapture"
                    roll = rng.random()
                    if roll < 0.012:
                        effort_text = ""
                        expected_exclusions["missing_effort"] += 1
                        expected_exclusions_by_batch.setdefault(batch_id, {}).setdefault(
                            "missing_effort", 0
                        )
                        expected_exclusions_by_batch[batch_id]["missing_effort"] += 1
                    elif roll < 0.024:
                        effort_text = f"{0.001 + rng.random() * 0.03:.6f}"
                        expected_exclusions["low_effort"] += 1
                        expected_exclusions_by_batch.setdefault(batch_id, {}).setdefault(
                            "low_effort", 0
                        )
                        expected_exclusions_by_batch[batch_id]["low_effort"] += 1
                    elif roll < 0.029:
                        status = "invalid"
                        expected_exclusions["invalid_status"] += 1
                        expected_exclusions_by_batch.setdefault(batch_id, {}).setdefault(
                            "invalid_status", 0
                        )
                        expected_exclusions_by_batch[batch_id]["invalid_status"] += 1
                    writer.writerow([ring, batch_id, first_mark, round_date, effort_text, status])
                    total_rows += 1
                    if status == "recapture" and effort_text and float(effort_text) >= 0.05:
                        valid_events += 1
                        captured_by_round[r].append(individual)
                        per_round_counts[r] += 1
                        if rng.random() < 0.008:
                            writer.writerow(
                                [ring, batch_id, first_mark, round_date, effort_text, status]
                            )
                            total_rows += 1
                            expected_exclusions["duplicate_same_day"] += 1
                            expected_exclusions_by_batch.setdefault(batch_id, {}).setdefault(
                                "duplicate_same_day", 0
                            )
                            expected_exclusions_by_batch[batch_id]["duplicate_same_day"] += 1

            unique_individuals = len(
                {
                    individual
                    for captured in captured_by_round
                    for individual in captured
                }
            )
            equal_round = (
                sum(count / marked for count in per_round_counts) / rounds
                if rounds
                else 0.0
            )
            cumulative_detect = unique_individuals / marked
            batch_metrics[batch_id] = {
                "q": batch_q[batch_id],
                "marked": marked,
                "rounds": rounds,
                "unique": unique_individuals,
                "valid_events": sum(per_round_counts),
                "equal_round": equal_round,
                "cumulative_detect": cumulative_detect,
            }
            archive_rows.append(
                [batch_id, f"{equal_round:.10f}", marked, marked + sum(per_round_counts)]
            )

    with archive_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(
            ["batch_id", "equal_round_proportion", "marked_count", "record_count"]
        )
        writer.writerows(archive_rows)

    conclusion_rows = []
    ids = list(batch_metrics)
    for i, a in enumerate(ids):
        ma = batch_metrics[a]
        for b in ids[i + 1 :]:
            mb = batch_metrics[b]
            ratio = max(ma["q"], mb["q"]) / max(1e-9, min(ma["q"], mb["q"]))
            enough = ma["q"] > 0 and mb["q"] > 0 and min(ma["unique"], mb["unique"]) >= 3
            different = bool(enough and ratio >= 1.55)
            conclusion_rows.append([a, b, 1 if different else 0])
    with conclusions_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(["batch_a", "batch_b", "different"])
        writer.writerows(conclusion_rows)

    return {
        "records": records_path,
        "archive": archive_path,
        "conclusions": conclusions_path,
        "total_rows": total_rows,
        "valid_events": valid_events,
        "exclusions": expected_exclusions,
        "exclusions_by_batch": expected_exclusions_by_batch,
        "metrics": batch_metrics,
        "conclusion_rows": conclusion_rows,
    }


def run_case(binary: Path, data: dict, out_dir: Path, label: str) -> tuple[dict, float, float]:
    report_path = out_dir / f"report-{label}.json"
    before_children = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    started = time.perf_counter()
    subprocess.run(
        [
            str(binary),
            "--input",
            str(data["records"]),
            "--archive",
            str(data["archive"]),
            "--conclusions",
            str(data["conclusions"]),
            "--output",
            str(report_path),
            "--quiet",
        ],
        check=True,
    )
    elapsed = time.perf_counter() - started
    child_rss_kib = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    peak_mib = max(0.0, child_rss_kib / 1024.0 - before_children / 1024.0)
    with report_path.open(encoding="utf-8") as handle:
        return json.load(handle), elapsed, peak_mib


def check_case(report: dict, data: dict, elapsed: float, peak_mib: float, load: int) -> None:
    failures: list[str] = []
    re = report["record_accounting"]
    for reason, expected in data["exclusions"].items():
        actual = int(re["by_reason"][reason])
        if actual != expected:
            failures.append(f"{reason}: expected {expected}, got {actual}")
    if int(re["excluded_counted_as_valid"]) != 0:
        failures.append("excluded records were counted as valid")
    if int(re["valid_recapture_events"]) != data["valid_events"]:
        failures.append(
            f"valid events: expected {data['valid_events']}, got {re['valid_recapture_events']}"
        )
    for batch_id, expectations in data["exclusions_by_batch"].items():
        batch = next((x for x in report["batches"] if x["batch_id"] == batch_id), None)
        if batch is None:
            failures.append(f"missing batch {batch_id}")
            continue
        for reason, expected in expectations.items():
            actual = int(batch["exclusions"][reason])
            if actual != expected:
                failures.append(f"{batch_id}/{reason}: expected {expected}, got {actual}")

    archive = report["archive_comparison"]
    if abs(archive["mean_absolute_deviation"]) > 0.02:
        failures.append(f"archive MAE too high: {archive['mean_absolute_deviation']}")
    if abs(archive["mean_relative_deviation"]) > 0.02:
        failures.append(
            f"archive relative MAE too high: {archive['mean_relative_deviation']}"
        )
    if abs(archive["small_record_half_mae"] - archive["large_record_half_mae"]) > 0.015:
        failures.append("record-size halves show unstable archive deviation")

    coverage = report["coverage_summary"]
    if coverage["median_effective_coverage"] < 0.40:
        failures.append(
            f"coverage median too low: {coverage['median_effective_coverage']}"
        )
    if coverage["low_coverage_fraction"] > 0.05:
        failures.append(
            f"too many low-coverage batches: {coverage['low_coverage_fraction']}"
        )

    reference = report["difference_judgement"].get("reference_validation", {})
    if reference.get("agreement", 0.0) < 0.90:
        failures.append(f"difference agreement too low: {reference.get('agreement')}")
    batches = max(1, int(report["input"]["batches"]))
    if reference.get("batches_with_false_positive", 0) > 0.02 * batches:
        failures.append(
            "too many batches with false-positive differences: "
            f"{reference.get('batches_with_false_positive')}"
        )

    recommendations = report["recommendations"]
    rec_ids = [row["batch_id"] for row in recommendations]
    if len(rec_ids) != len(set(rec_ids)):
        failures.append("recommendation list contains duplicate batches")
    for row in recommendations:
        batch = next(x for x in report["batches"] if x["batch_id"] == row["batch_id"])
        if not batch["below_sufficiency"] or row["recommended_workdays"] <= 0:
            failures.append(f"invalid recommendation for {row['batch_id']}")

    if load == 80_000:
        if elapsed > 6.0:
            failures.append(f"80k runtime too high: {elapsed:.3f}s")
        if peak_mib > 448.0:
            failures.append(f"80k peak RSS too high: {peak_mib:.1f}MiB")
    else:
        if elapsed > 40.0:
            failures.append(f"600k runtime too high: {elapsed:.3f}s")
        memory_ok = (peak_mib <= 192.0 and report["performance"]["records_per_second"] >= 25000.0) or (
            peak_mib <= 448.0 and report["performance"]["records_per_second"] >= 50000.0
        )
        if not memory_ok:
            failures.append(
                f"resource combination failed: {peak_mib:.1f}MiB, "
                f"{report['performance']['records_per_second']:.0f} records/s"
            )

    summary = {
        "load": load,
        "elapsed_s": round(elapsed, 4),
        "peak_rss_mib": round(peak_mib, 2),
        "throughput": round(report["performance"]["records_per_second"]),
        "archive_mae": archive["mean_absolute_deviation"],
        "archive_relative_mae": archive["mean_relative_deviation"],
        "coverage_median": coverage["median_effective_coverage"],
        "low_coverage_fraction": coverage["low_coverage_fraction"],
        "difference_agreement": reference.get("agreement"),
        "false_positive_batches": reference.get("batches_with_false_positive"),
        "different_pairs": report["difference_judgement"]["different_pairs"],
    }
    print(json.dumps(summary, ensure_ascii=False))
    if failures:
        raise AssertionError("\n".join(failures))


def main() -> int:
    if len(sys.argv) < 3:
        print("usage: synthetic_check.py <gsb_report> <work-dir>", file=sys.stderr)
        return 2
    binary = Path(sys.argv[1]).resolve()
    work = Path(sys.argv[2]).resolve()
    full = os.environ.get("GSB_FULL_LOAD", "1") != "0"
    loads = [(80_000, 80), (600_000, 400)] if full else [(80_000, 80)]
    for index, (rows, batches) in enumerate(loads):
        data = make_dataset(work / f"data-{rows}", rows, batches, seed=7000 + index)
        report, elapsed, peak = run_case(binary, data, work, str(rows))
        check_case(report, data, elapsed, peak, rows)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
