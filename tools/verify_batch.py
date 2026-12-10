#!/usr/bin/env python3
"""Compare reed_cli results with independent expected offsets and check the
business/performance clauses encoded in the task statement.

Exit code is 0 only when every strict check passes.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path


def load_jsonl(path: Path) -> list[dict]:
    rows = []
    with path.open("r", encoding="utf-8") as handle:
        for line_number, line in enumerate(handle, 1):
            line = line.strip()
            if not line:
                continue
            try:
                rows.append(json.loads(line))
            except json.JSONDecodeError as exc:
                raise SystemExit(f"{path}:{line_number}: invalid JSON: {exc}")
    return rows


def verify_offsets(results: list[dict], expected: list[dict]) -> list[str]:
    errors: list[str] = []
    expected_by_id = {row["id"]: row for row in expected}
    if len(results) != len(expected):
        errors.append(
            f"entry count mismatch: results={len(results)} expected={len(expected)}")
    result_ids = [row["id"] for row in results]
    expected_ids = [row["id"] for row in expected]
    if result_ids != expected_ids:
        mismatched_order = [
            (i, a, b) for i, (a, b) in enumerate(zip(result_ids, expected_ids))
            if a != b
        ]
        errors.append(
            f"id/order mismatch: {len(mismatched_order)} positions differ; "
            f"first={mismatched_order[:3]}")
    for row in results:
        expected_row = expected_by_id.get(row["id"])
        if expected_row is None:
            errors.append(f"result id {row['id']!r} has no expected record")
            continue
        if row.get("status") != "OK":
            errors.append(
                f"{row['id']}: result status {row.get('status')} "
                f"(offset={row.get('offset')}) but expected an offset")
            continue
        if row.get("offset") != expected_row["offset"]:
            errors.append(
                f"{row['id']}: offset mismatch got={row.get('offset')} "
                f"expected={expected_row['offset']} "
                f"length={row.get('length', expected_row.get('length'))} "
                f"category={expected_row.get('category')}")
        if row.get("length") != expected_row.get("length"):
            errors.append(
                f"{row['id']}: length mismatch got={row.get('length')} "
                f"expected={expected_row.get('length')}")
    return errors


def check_summary(summary: dict, expected: list[dict], args: argparse.Namespace,
                  errors: list[str], notes: list[str]) -> None:
    expected_elements = sum(int(row.get("length", 0)) for row in expected)
    if summary.get("processed_elements") != expected_elements:
        errors.append(
            f"summary processed_elements={summary.get('processed_elements')} "
            f"!= expected element total={expected_elements}")
    if summary.get("sequence_count") != len(expected):
        errors.append(
            f"summary sequence_count={summary.get('sequence_count')} "
            f"!= expected entries={len(expected)}")
    if summary.get("result_entry_count") != len(expected):
        errors.append(
            f"summary result_entry_count={summary.get('result_entry_count')} "
            f"!= expected entries={len(expected)}")

    elapsed = float(summary.get("elapsed_seconds", 0.0))
    throughput = float(summary.get("throughput_elements_per_second", 0.0))
    if elapsed > 0:
        recomputed = expected_elements / elapsed
        if abs(recomputed - throughput) > max(1.0, throughput * 1e-6):
            errors.append(
                f"summary throughput {throughput:.1f} inconsistent with "
                f"elements/elapsed {recomputed:.1f}")
        notes.append(f"end-to-end elapsed={elapsed:.4f}s "
                     f"throughput={throughput/1e6:.3f} Melem/s")

    rss_mib = float(summary.get("peak_rss_mib", 0.0))
    notes.append(f"peak_rss={rss_mib:.1f} MiB")
    if args.max_rss_mib is not None and rss_mib > args.max_rss_mib + 0.05:
        errors.append(f"peak RSS {rss_mib:.1f} MiB exceeds limit "
                      f"{args.max_rss_mib} MiB")

    if args.min_throughput is not None and throughput < args.min_throughput:
        errors.append(
            f"throughput {throughput/1e6:.3f} Melem/s below required "
            f"{args.min_throughput/1e6:.1f} Melem/s")

    timing = summary.get("kernel_timing") or {}
    ratio = float(timing.get("long_short_ratio", 0.0))
    if args.require_kernel_ratio is not None and ratio > 0:
        notes.append(
            f"kernel bucket ratio long(>=8192)/short(==64)={ratio:.2f} "
            f"(long n={timing.get('long_len_ge_8192_count')}, "
            f"short n={timing.get('short_len_eq_64_count')})")
        if ratio > args.require_kernel_ratio:
            errors.append(
                f"kernel long/short ratio {ratio:.2f} exceeds "
                f"{args.require_kernel_ratio}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--results", required=True, type=Path)
    parser.add_argument("--expected", required=True, type=Path)
    parser.add_argument("--summary", type=Path)
    parser.add_argument("--min-throughput", type=float, default=None)
    parser.add_argument("--max-rss-mib", type=float, default=None)
    parser.add_argument("--require-kernel-ratio", type=float, default=None)
    parser.add_argument("--json-report", type=Path)
    args = parser.parse_args(argv)

    results = load_jsonl(args.results)
    expected = load_jsonl(args.expected)
    errors = verify_offsets(results, expected)
    notes: list[str] = []
    summary = None
    if args.summary is not None and args.summary.exists():
        summary = json.loads(args.summary.read_text(encoding="utf-8"))
        check_summary(summary, expected, args, errors, notes)

    report = {
        "results": str(args.results),
        "expected": str(args.expected),
        "result_entries": len(results),
        "expected_entries": len(expected),
        "mismatches": len(errors),
        "errors": errors,
        "notes": notes,
        "summary": summary,
    }
    if args.json_report:
        args.json_report.write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8")

    print(f"[verify] entries results={len(results)} expected={len(expected)}")
    for note in notes:
        print(f"[verify] {note}")
    if errors:
        print(f"[verify] FAILED with {len(errors)} problem(s):", file=sys.stderr)
        for error in errors[:50]:
            print(f"  - {error}", file=sys.stderr)
        if len(errors) > 50:
            print(f"  ... and {len(errors) - 50} more", file=sys.stderr)
        return 1
    print("[verify] OK: every offset matches the independent oracle")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
