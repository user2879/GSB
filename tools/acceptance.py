#!/usr/bin/env python3
"""Independent acceptance checks for bridge-kernel outputs."""

from __future__ import annotations

import argparse
import csv
import json
import math
import sys
from collections import defaultdict
from pathlib import Path


def parse_float(text: str):
    text = text.strip()
    if not text or text.lower() in {"na", "null", "nan"}:
        return None
    return float(text)


def axis_step(nodes: list[float], index: int) -> float:
    return nodes[index + 1] - nodes[index]


def classify_point(axes: list[list[float]], point: tuple[float, float, float]):
    boundary = False
    for nodes, value in zip(axes, point):
        if not math.isfinite(value):
            return "invalid"
        if value < nodes[0]:
            if nodes[0] - value > axis_step(nodes, 0):
                return "out"
            boundary = True
        elif value > nodes[-1]:
            if value - nodes[-1] > axis_step(nodes, len(nodes) - 2):
                return "out"
            boundary = True
        elif value == nodes[0] or value == nodes[-1]:
            boundary = True
    return "boundary" if boundary else "inside"


def load_grid(path: str):
    axes = [set(), set(), set()]
    grid_rows = 0
    with open(path, newline="", encoding="utf-8") as handle:
        reader = csv.reader(handle)
        header = next(reader)
        normalized = [item.strip().lower() for item in header]
        indexes = [
            next(i for i, item in enumerate(normalized) if "temp" in item or "温度" in item),
            next(i for i, item in enumerate(normalized) if "traffic" in item or "flow" in item or "车" in item),
            next(i for i, item in enumerate(normalized) if "age" in item or "龄" in item),
            next(i for i, item in enumerate(normalized) if "coeff" in item or "factor" in item or "系数" in item),
        ]
        for row in reader:
            if not row:
                continue
            grid_rows += 1
            for axis, index in enumerate(indexes[:3]):
                axes[axis].add(float(row[index]))
    return [sorted(values) for values in axes], grid_rows


def run_acceptance(args) -> dict:
    summary = json.loads((Path(args.output_dir) / "summary.json").read_text(encoding="utf-8"))
    config = json.loads(Path(args.config).read_text(encoding="utf-8"))
    tight = float(config.get("tight_tolerance", 1e-6))
    loose = float(config.get("loose_tolerance", 1e-3))
    tight_ratio_min = float(config.get("tight_ratio", 0.999))
    cap = int(config.get("overlimit_cap", 4096))
    increment_limit = float(config.get("max_increment_mib", 64.0))
    axes, grid_rows = load_grid(args.grid)

    per_batch = defaultdict(lambda: {
        "points": 0,
        "compared": 0,
        "tight": 0,
        "loose": 0,
        "out": 0,
        "invalid_boundary": 0,
        "max_error": 0.0,
    })
    failures: list[str] = []
    total_points = 0
    total_compared = 0
    total_tight = 0
    total_loose = 0

    query_handle = open(args.queries, newline="", encoding="utf-8")
    reference_handle = open(args.reference, newline="", encoding="utf-8")
    output_handle = open(Path(args.output_dir) / "coefficients.csv", newline="", encoding="utf-8")
    query_reader = csv.reader(query_handle)
    reference_reader = csv.reader(reference_handle)
    output_reader = csv.reader(output_handle)
    next(query_reader)
    next(reference_reader)
    next(output_reader)
    for line_number, (query, reference, output) in enumerate(
            zip(query_reader, reference_reader, output_reader), start=2):
        if not query or not reference or not output:
            failures.append(f"empty row near line {line_number}")
            break
        batch_id = query[0].strip()
        point_id = int(query[1])
        point = (float(query[2]), float(query[3]), float(query[4]))
        expected = parse_float(reference[2] if len(reference) > 2 else "")
        out_batch = output[0].strip()
        out_point = int(output[2])
        coefficient_text = output[3].strip()
        status = output[4].strip() if len(output) > 4 else ""
        expected_batch_index = (
            str(int(batch_id[1:]))
            if batch_id.startswith("B") and batch_id[1:].isdigit()
            else None
        )
        if expected_batch_index is not None and out_batch != expected_batch_index:
            failures.append(f"batch index mismatch at line {line_number}")
        if out_point != point_id:
            failures.append(f"point index mismatch at line {line_number}")
        kind = classify_point(axes, point)
        stats = per_batch[batch_id]
        stats["points"] += 1
        total_points += 1

        if kind == "out":
            stats["out"] += 1
            if status != "OUT_OF_RANGE":
                failures.append(f"far-out point lacks OUT_OF_RANGE: {batch_id}/{point_id}")
            if coefficient_text:
                failures.append(f"far-out point has numeric coefficient: {batch_id}/{point_id}")
            continue
        if status != "OK" or not coefficient_text:
            if kind == "boundary":
                stats["invalid_boundary"] += 1
            failures.append(
                f"in-grid point not numeric: {batch_id}/{point_id} "
                f"kind={kind} status={status} coefficient={coefficient_text!r}"
            )
            continue
        coefficient = float(coefficient_text)
        if not math.isfinite(coefficient):
            failures.append(f"non-finite output coefficient: {batch_id}/{point_id}")
            continue
        if expected is None:
            failures.append(f"reference missing for in-grid point: {batch_id}/{point_id}")
            continue
        error = abs(coefficient - expected)
        stats["compared"] += 1
        stats["max_error"] = max(stats["max_error"], error)
        total_compared += 1
        if error <= tight:
            stats["tight"] += 1
            total_tight += 1
        if error <= loose:
            stats["loose"] += 1
            total_loose += 1

    extra_query = next(query_reader, None)
    extra_reference = next(reference_reader, None)
    extra_output = next(output_reader, None)
    if extra_query is not None or extra_reference is not None or extra_output is not None:
        failures.append("query/reference/output row counts differ")

    query_handle.close()
    reference_handle.close()
    output_handle.close()

    for batch_id, stats in per_batch.items():
        if stats["compared"] == 0:
            failures.append(f"batch {batch_id} has no comparable points")
            continue
        tight_ratio = stats["tight"] / stats["compared"]
        if tight_ratio < tight_ratio_min:
            failures.append(f"batch {batch_id} tight ratio {tight_ratio}")
        if stats["loose"] != stats["compared"]:
            failures.append(f"batch {batch_id} loose ratio below 1")
        if stats["invalid_boundary"] != 0:
            failures.append(f"batch {batch_id} has undefined boundary results")

    if total_compared == 0:
        failures.append("no comparable points")
    elif total_tight / total_compared < tight_ratio_min:
        failures.append("overall tight ratio below configured minimum")
    if total_loose != total_compared:
        failures.append("overall loose threshold is not satisfied by every point")

    overlimits_by_batch = defaultdict(list)
    overlimit_path = Path(args.output_dir) / "overlimits.csv"
    with overlimit_path.open(newline="", encoding="utf-8") as handle:
        reader = csv.reader(handle)
        next(reader)
        for row in reader:
            if not row:
                continue
            overlimits_by_batch[int(row[0])].append(row)
    for batch_index, rows in overlimits_by_batch.items():
        if len(rows) > cap:
            failures.append(f"batch {batch_index} over-limit list exceeds cap")
        errors = [float(row[8]) for row in rows]
        if errors != sorted(errors, reverse=True):
            failures.append(f"batch {batch_index} over-limit list is not descending")

    resources = summary["resources"]
    p95 = float(resources["p95_ms"])
    maximum = float(resources["max_batch_ms"])
    peak = float(resources["peak_rss_mib"])
    steady = float(resources.get("current_rss_mib", peak))
    increment = float(resources["working_increment_mib"])
    if p95 > 0.0 and maximum > 2.5 * p95:
        failures.append(f"slowest batch {maximum:.3f} ms exceeds 2.5 * P95")
    if increment > increment_limit:
        failures.append(
            f"working increment {increment:.3f} MiB exceeds {increment_limit:.3f} MiB"
        )
    tier_a = p95 <= 180.0 and peak <= 200.0 and steady <= 200.0 and increment <= increment_limit
    tier_b = p95 <= 90.0 and peak <= 340.0 and steady <= 340.0 and increment <= increment_limit
    if not (tier_a or tier_b):
        failures.append("latency/memory combination is outside both accepted tiers")
    if summary.get("status") != "PASS":
        failures.append(f"kernel summary status is {summary.get('status')!r}")

    report = {
        "status": "PASS" if not failures else "FAIL",
        "failures": failures,
        "grid_nodes": grid_rows,
        "batches": len(per_batch),
        "points": total_points,
        "compared": total_compared,
        "tight_ratio": total_tight / total_compared if total_compared else 0.0,
        "loose_ratio": total_loose / total_compared if total_compared else 0.0,
        "p95_ms": p95,
        "max_batch_ms": maximum,
        "peak_rss_mib": peak,
        "working_increment_mib": increment,
        "summary_status": summary.get("status"),
    }
    return report


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--grid", required=True)
    parser.add_argument("--queries", required=True)
    parser.add_argument("--reference", required=True)
    parser.add_argument("--output-dir", required=True)
    parser.add_argument("--config", required=True)
    args = parser.parse_args()
    report = run_acceptance(args)
    print(json.dumps(report, indent=2, sort_keys=True))
    sys.exit(0 if report["status"] == "PASS" else 1)


if __name__ == "__main__":
    main()
