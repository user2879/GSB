#!/usr/bin/env python3
"""Compare emitted strain results against the independent reference TSV."""

from __future__ import annotations

import argparse
import csv
import json
import sys
from pathlib import Path
from typing import Iterable, Sequence


RESULT_FIELDS = [
    "strain_id",
    "medium",
    "status",
    "registered_interval_count",
    "unique_interval_count",
    "target_condition_found",
    "condition_version",
    "target_version",
    "candidate_target_count",
    "candidate_interval_count",
    "intersection_cardinality",
    "candidate_target_ids",
    "candidate_interval_ids",
]


def split_ids(value: str) -> list[str]:
    return [] if not value else value.split(",")


def read_tsv(path: Path) -> list[dict[str, str]]:
    with path.open("r", encoding="utf-8", newline="") as handle:
        return list(csv.DictReader(handle, delimiter="\t"))


def parse_int(value: str, field: str, row: dict[str, str]) -> int:
    try:
        return int(value)
    except (TypeError, ValueError) as error:
        raise AssertionError(
            f"invalid integer {field}={value!r} for {row.get('strain_id', '<unknown>')}"
        ) from error


def check_result_summary(result_dir: Path, rows: list[dict[str, str]]) -> dict[str, int]:
    summary_path = result_dir / "summary.json"
    if not summary_path.exists():
        raise AssertionError(f"missing summary: {summary_path}")
    summary = json.loads(summary_path.read_text(encoding="utf-8"))
    if summary.get("processed_strain_count") != len(rows):
        raise AssertionError(
            f"{result_dir}: summary processed={summary.get('processed_strain_count')} "
            f"rows={len(rows)}"
        )
    if summary.get("declared_strain_count") != len(rows):
        raise AssertionError(
            f"{result_dir}: summary declared={summary.get('declared_strain_count')} "
            f"rows={len(rows)}"
        )
    if summary.get("silently_skipped_strain_count") != 0:
        raise AssertionError(f"{result_dir}: silently skipped strains are non-zero")
    if summary.get("no_silent_skip") is not True:
        raise AssertionError(f"{result_dir}: no_silent_skip is not true")

    counts = summary.get("status_counts", {})
    row_statuses: dict[str, int] = {}
    for row in rows:
        row_statuses[row["status"]] = row_statuses.get(row["status"], 0) + 1
    for status in [
        "normal",
        "empty_intervals",
        "single_interval",
        "all_duplicate_intervals",
        "duplicate_intervals",
    ]:
        expected = row_statuses.get(status, 0)
        if counts.get(status) != expected:
            raise AssertionError(
                f"{result_dir}: status {status} count={counts.get(status)} expected={expected}"
            )
    return {key: int(value) for key, value in summary.get("status_counts", {}).items()}


def checked_order(rows: Iterable[dict[str, str]], label: str) -> None:
    previous = None
    for row in rows:
        cardinality = parse_int(row["intersection_cardinality"], "cardinality", row)
        key = (-cardinality, row["strain_id"])
        if previous is not None and key < previous:
            raise AssertionError(
                f"{label}: result order mismatch near {row['strain_id']}: "
                f"expected cardinality descending then strain id ascending"
            )
        previous = key


def compare(reference_path: Path, result_dirs: Sequence[Path]) -> str:
    reference_rows = read_tsv(reference_path)
    reference = {row["strain_id"]: row for row in reference_rows}
    if len(reference) != len(reference_rows):
        raise AssertionError("duplicate strain ids in independent reference")

    actual: dict[str, dict[str, str]] = {}
    for result_dir in result_dirs:
        rows = read_tsv(result_dir / "strains.tsv")
        checked_order(rows, str(result_dir))
        check_result_summary(result_dir, rows)
        for row in rows:
            strain_id = row["strain_id"]
            if strain_id in actual:
                raise AssertionError(f"strain appears in more than one result set: {strain_id}")
            actual[strain_id] = row

    missing = sorted(set(reference) - set(actual))
    extra = sorted(set(actual) - set(reference))
    if missing or extra:
        raise AssertionError(
            f"strain id mismatch: missing={missing[:8]} extra={extra[:8]} "
            f"missing_count={len(missing)} extra_count={len(extra)}"
        )

    mismatches: list[str] = []
    for strain_id in sorted(reference):
        expected = reference[strain_id]
        got = actual[strain_id]
        scalar_fields = [
            "medium",
            "status",
            "registered_interval_count",
            "unique_interval_count",
            "target_condition_found",
            "condition_version",
            "target_version",
            "intersection_cardinality",
        ]
        for field in scalar_fields:
            if expected[field] != got[field]:
                mismatches.append(
                    f"{strain_id}:{field}: expected={expected[field]!r} got={got[field]!r}"
                )

        expected_targets = split_ids(expected["candidate_target_ids"])
        got_targets = split_ids(got["candidate_target_ids"])
        if got_targets != sorted(got_targets):
            mismatches.append(f"{strain_id}: candidate target ids are not ascending")
        if set(expected_targets) != set(got_targets):
            mismatches.append(
                f"{strain_id}: target membership mismatch "
                f"missing={sorted(set(expected_targets)-set(got_targets))[:5]} "
                f"extra={sorted(set(got_targets)-set(expected_targets))[:5]}"
            )
        if len(set(got_targets)) != len(got_targets):
            mismatches.append(f"{strain_id}: duplicate candidate target ids")
        if int(got["candidate_target_count"]) != len(got_targets):
            mismatches.append(f"{strain_id}: candidate_target_count inconsistent")

        expected_intervals = split_ids(expected["candidate_interval_ids"])
        got_intervals = split_ids(got["candidate_interval_ids"])
        if got_intervals != sorted(got_intervals):
            mismatches.append(f"{strain_id}: candidate interval ids are not ascending")
        if set(expected_intervals) != set(got_intervals):
            mismatches.append(
                f"{strain_id}: interval membership mismatch "
                f"missing={sorted(set(expected_intervals)-set(got_intervals))[:5]} "
                f"extra={sorted(set(got_intervals)-set(expected_intervals))[:5]}"
            )
        if len(set(got_intervals)) != len(got_intervals):
            mismatches.append(f"{strain_id}: duplicate candidate interval ids")
        if int(got["candidate_interval_count"]) != len(got_intervals):
            mismatches.append(f"{strain_id}: candidate_interval_count inconsistent")

        if mismatches and len(mismatches) >= 20:
            break

    if mismatches:
        raise AssertionError("verification mismatches:\n" + "\n".join(mismatches[:20]))

    status_counts = {row["status"] for row in reference_rows}
    return (
        f"VERIFY_OK strains={len(reference_rows)} result_sets={len(result_dirs)} "
        f"statuses={','.join(sorted(status_counts))}"
    )


def main(argv: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--results", action="append", required=True,
                        help="result directory; may be passed more than once")
    parser.add_argument("--reference", required=True)
    args = parser.parse_args(argv)
    message = compare(Path(args.reference), [Path(item) for item in args.results])
    print(message)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except AssertionError as error:
        print(f"VERIFY_FAILED {error}", file=sys.stderr)
        raise SystemExit(1)

