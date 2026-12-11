#!/usr/bin/env python3
"""Compare kernel output against the independent expected intersection table."""

from __future__ import annotations

import argparse
import csv
import json
import math
from pathlib import Path


def read_csv(path: Path) -> list[dict[str, str]]:
    with path.open("r", encoding="utf-8", newline="") as handle:
        return list(csv.DictReader(handle))


def as_int(row: dict[str, str], key: str) -> int:
    return int(row[key])


def as_float(row: dict[str, str], key: str) -> float:
    return float(row[key])


def verify(batch_dir: Path, output_dir: Path, coordinate_tolerance: float) -> dict:
    manifest = batch_dir / "batch.txt"
    if not manifest.is_file():
        raise RuntimeError(f"missing manifest: {manifest}")
    expected_dir = batch_dir / "expected"
    expected_summary = json.loads(
        (expected_dir / "summary.json").read_text(encoding="utf-8")
    )
    actual_summary = json.loads(
        (output_dir / "batch_summary.json").read_text(encoding="utf-8")
    )

    errors: list[str] = []
    mismatch_count = 0
    total_rows = 0
    duplicate_count = 0
    level_count = int(expected_summary["level_count"])

    scalar_checks = (
        "grid_rows",
        "grid_cols",
        "level_count",
        "total_intersections",
        "missing_cell_count",
        "duplicate_intersection_count",
    )
    for key in scalar_checks:
        if actual_summary.get(key) != expected_summary.get(key):
            errors.append(
                f"summary {key}: expected {expected_summary.get(key)!r}, "
                f"got {actual_summary.get(key)!r}"
            )
            mismatch_count += 1

    actual_counts = [
        int(item["intersections"]) for item in actual_summary["level_counts"]
    ]
    expected_counts = [int(value) for value in expected_summary["level_counts"]]
    if actual_counts != expected_counts:
        errors.append(
            f"summary level_counts: expected {expected_counts!r}, got {actual_counts!r}"
        )
        mismatch_count += abs(sum(actual_counts) - sum(expected_counts)) or 1

    for level_index in range(level_count):
        expected_path = expected_dir / f"level_{level_index:03d}.csv"
        actual_path = output_dir / f"level_{level_index:03d}.csv"
        expected_rows = read_csv(expected_path)
        actual_rows = read_csv(actual_path)
        total_rows += len(actual_rows)
        if len(actual_rows) != expected_counts[level_index]:
            errors.append(
                f"level {level_index} summary/table count mismatch: "
                f"summary {expected_counts[level_index]}, rows {len(actual_rows)}"
            )
            mismatch_count += 1
        if len(actual_rows) != len(expected_rows):
            errors.append(
                f"level {level_index} row count: expected {len(expected_rows)}, "
                f"got {len(actual_rows)}"
            )
            mismatch_count += abs(len(actual_rows) - len(expected_rows))

        seen: set[tuple[float, float]] = set()
        for row_index, (expected, actual) in enumerate(
            zip(expected_rows, actual_rows)
        ):
            local_errors: list[str] = []
            if as_int(actual, "level_index") != as_int(expected, "level_index"):
                local_errors.append("level_index")
            expected_x = as_float(expected, "x")
            expected_y = as_float(expected, "y")
            actual_x = as_float(actual, "x")
            actual_y = as_float(actual, "y")
            if not (
                math.isclose(
                    actual_x, expected_x, rel_tol=0.0, abs_tol=coordinate_tolerance
                )
                and math.isclose(
                    actual_y, expected_y, rel_tol=0.0, abs_tol=coordinate_tolerance
                )
            ):
                local_errors.append("x/y")
            for key in ("cell_row", "cell_col", "cell_id", "direction", "exact_corner"):
                if as_int(actual, key) != as_int(expected, key):
                    local_errors.append(key)
            if actual["edge"] != expected["edge"]:
                local_errors.append("edge")
            if local_errors:
                mismatch_count += 1
                if len(errors) < 30:
                    errors.append(
                        f"level {level_index} row {row_index}: "
                        + ",".join(local_errors)
                    )
            coordinate_key = (round(actual_x, 14), round(actual_y, 14))
            if coordinate_key in seen:
                duplicate_count += 1
            seen.add(coordinate_key)

    if total_rows != int(actual_summary["total_intersections"]):
        errors.append(
            "summary total does not equal emitted CSV rows: "
            f"{actual_summary['total_intersections']} vs {total_rows}"
        )
        mismatch_count += 1
    if duplicate_count != int(expected_summary["duplicate_intersection_count"]):
        errors.append(
            f"duplicate crossing count: expected "
            f"{expected_summary['duplicate_intersection_count']}, got {duplicate_count}"
        )
        mismatch_count += duplicate_count

    return {
        "ok": mismatch_count == 0 and not errors,
        "mismatch_count": mismatch_count,
        "rows": total_rows,
        "duplicate_count": duplicate_count,
        "missing_cell_count": actual_summary.get("missing_cell_count"),
        "batch_seconds": actual_summary.get("batch_seconds"),
        "throughput_cells_per_second": actual_summary.get(
            "throughput_cells_per_second"
        ),
        "peak_rss_mib": actual_summary.get("peak_rss_mib"),
        "errors": errors,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("batch")
    parser.add_argument("output")
    parser.add_argument("--coordinate-tolerance", type=float, default=0.0)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        result = verify(
            Path(args.batch), Path(args.output), args.coordinate_tolerance
        )
    except Exception as error:  # noqa: BLE001 - command-line reporting
        print(f"VERIFY_ERROR {error}")
        return 2
    if args.json:
        print(json.dumps(result, indent=2, sort_keys=True))
    elif result["ok"]:
        print(
            f"VERIFY_OK rows={result['rows']} "
            f"missing_cells={result['missing_cell_count']} "
            f"duplicates={result['duplicate_count']} "
            f"batch_ms={float(result['batch_seconds']) * 1000.0:.6f} "
            f"throughput={float(result['throughput_cells_per_second']):.6e} "
            f"peak_rss_mib={float(result['peak_rss_mib']):.3f}"
        )
    else:
        print(
            f"VERIFY_FAIL mismatches={result['mismatch_count']} "
            f"rows={result['rows']}"
        )
        for error in result["errors"]:
            print(f"  {error}")
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
