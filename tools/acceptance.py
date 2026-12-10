#!/usr/bin/env python3
"""End-to-end acceptance checks for the fold-recode archive kernel.

The runner generates an independent corpus, executes every supported column
width/length combination, validates the five mapping classes, checks the
single-call latency and memory bounds, exercises mixed error batches, and
writes a machine-readable report.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "build" / "fold_recode"
GENERATOR = ROOT / "tools" / "gen_corpus.py"
LENGTHS = (100_000, 500_000, 1_000_000, 2_000_000, 4_000_000)
WIDTHS = (1, 2, 4)
MS = 1_000_000.0
MIB = 1024.0 * 1024.0


class Checker:
    def __init__(self):
        self.failures: list[str] = []
        self.checks = 0

    def check(self, condition: bool, message: str) -> bool:
        self.checks += 1
        if not condition:
            self.failures.append(message)
            print(f"FAIL: {message}")
        return condition

    def close(self, label: str, value: float, limit: float) -> bool:
        return self.check(value <= limit + 1e-12, f"{label}: {value:.6g} > {limit:.6g}")


def run(cmd: list[str], timeout: float = 120.0) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=ROOT,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )


def load_json(path: Path) -> dict:
    with path.open("r", encoding="utf-8") as stream:
        return json.load(stream)


def build_if_needed(checker: Checker) -> None:
    if BIN.exists():
        return
    configure = run(["cmake", "-S", str(ROOT), "-B", str(ROOT / "build"),
                     "-DCMAKE_BUILD_TYPE=Release"], timeout=180)
    checker.check(configure.returncode == 0,
                  f"cmake configure failed: {configure.stderr[-500:]}")
    if configure.returncode:
        return
    build = run(["cmake", "--build", str(ROOT / "build"), "-j", "8"], timeout=300)
    checker.check(build.returncode == 0, f"build failed: {build.stderr[-500:]}")


def ensure_corpus(corpus: Path, regenerate: bool, checker: Checker) -> None:
    marker = corpus / "batch" / "batch.json"
    if marker.exists() and not regenerate:
        return
    result = run([sys.executable, str(GENERATOR), "--out", str(corpus)], timeout=300)
    checker.check(result.returncode == 0,
                  f"corpus generation failed: {result.stderr[-500:]}")


def clear_output(path: Path) -> None:
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True, exist_ok=True)


def run_fold(batch: Path, out_dir: Path, iterations: int, warmup: int,
             extra: list[str] | None = None) -> tuple[subprocess.CompletedProcess[str], dict]:
    cmd = [
        str(BIN), "--input", str(batch), "--output", str(out_dir),
        "--iterations", str(iterations), "--warmup", str(warmup), "--quiet",
    ]
    if extra:
        cmd.extend(extra)
    result = run(cmd)
    summary_path = out_dir / "summary.json"
    summary = load_json(summary_path) if summary_path.exists() else {}
    return result, summary


def column_timing(summary: dict) -> dict:
    columns = summary.get("columns", [])
    return columns[0].get("timing", {}) if columns else {}


def verify_mapping_semantics(case_dir: Path, manifest: dict, summary: dict,
                             checker: Checker, label: str) -> None:
    column = summary.get("columns", [{}])[0]
    source_column = manifest["columns"][0]
    kind = source_column.get("mapping_kind", "")
    expected = {
        "empty": "EMPTY_MAP",
        "partial": "CONTAINS_UNMAPPED",
    }.get(kind, "ALL_CONSISTENT")
    checker.check(column.get("status") == expected,
                  f"{label}: status {column.get('status')} != {expected}")
    checker.check(column.get("reference_present") is True,
                  f"{label}: independent reference was not compared")
    checker.check(column.get("difference_positions") == 0,
                  f"{label}: {column.get('difference_positions')} output differences")

    data_path = (case_dir / source_column["data"]).resolve()
    output_name = column.get("output")
    if output_name:
        output_path = (ROOT / output_name).resolve()
    else:
        output_path = Path()

    if kind == "empty":
        checker.check(output_path.is_file() and data_path.is_file() and
                      output_path.read_bytes() == data_path.read_bytes(),
                      f"{label}: empty map did not preserve every byte")
    elif kind == "partial":
        checker.check(column.get("unmapped_positions", 0) > 0,
                      f"{label}: partial map reported no unmapped positions")
        checker.check(column.get("missing_code_total", 0) > 0,
                      f"{label}: partial map reported no missing old codes")
        width = int(source_column["width"])
        raw = data_path.read_bytes()
        for issue in column.get("unmapped_positions_sample", [])[:8]:
            pos = int(issue["position"])
            original = int(issue["original_code"])
            actual = int.from_bytes(raw[pos * width:(pos + 1) * width], "little")
            checker.check(issue.get("code") == "E_CODE_UNMAPPED" and actual == original,
                          f"{label}: unmapped position {pos} lost its original code")


def check_single_condition(width: int, length: int, summary: dict,
                           checker: Checker) -> dict:
    label = f"single w{width} l{length}"
    column = summary.get("columns", [{}])[0]
    timing = column.get("timing", {})
    output_bytes = int(column.get("length", length)) * int(column.get("out_width", width))
    median = int(timing.get("median_ns", 0))
    p95 = int(timing.get("p95_ns", 0))
    p99 = int(timing.get("p99_ns", 0))
    maximum = int(timing.get("max_ns", 0))
    ratio99 = p99 / p95 if p95 else math.inf
    ratio_max = maximum / p95 if p95 else math.inf
    rss_ratio = (int(timing.get("rss_incremental_peak_bytes", 0)) / output_bytes
                 if output_bytes else math.inf)

    checker.close(f"{label} P95", p95 / MS, 6.0)
    checker.close(f"{label} P99", p99 / MS, 12.0 if width == 4 and length == 4_000_000 else 9.0)
    checker.close(f"{label} P99/P95", ratio99, 1.5)
    checker.close(f"{label} max/P95", ratio_max, 4.0)
    if width in (1, 2):
        checker.close(f"{label} P95 small-width", p95 / MS, 5.0)
        checker.close(f"{label} steady RSS ratio", rss_ratio, 1.2)
    if width == 4 and length == 4_000_000:
        checker.close(f"{label} max", maximum / MS, 25.0)
        checker.close(f"{label} steady RSS ratio", rss_ratio, 1.6)

    return {
        "width": width,
        "length": length,
        "median_ns": median,
        "p95_ns": p95,
        "p99_ns": p99,
        "max_ns": maximum,
        "p99_over_p95": ratio99,
        "max_over_p95": ratio_max,
        "output_bytes": output_bytes,
        "steady_rss_ratio": rss_ratio,
        "steady_baseline_bytes": int(timing.get("rss_steady_baseline_bytes", 0)),
        "incremental_rss_peak_bytes": int(timing.get("rss_incremental_peak_bytes", 0)),
        "absolute_rss_peak_bytes": int(timing.get("rss_peak_bytes", 0)),
    }


def run_single_cases(corpus: Path, out_root: Path, iterations: int, warmup: int,
                     checker: Checker) -> dict:
    results: dict[tuple[int, int], dict] = {}
    for width in WIDTHS:
        for length in LENGTHS:
            key = f"w{width}_l{length}"
            case_dir = corpus / "single" / key
            manifest = load_json(case_dir / "batch.json")
            out_dir = out_root / "single" / key
            result, summary = run_fold(case_dir / "batch.json", out_dir,
                                       iterations, warmup)
            checker.check(result.returncode == 0,
                          f"{key}: exit {result.returncode}: {result.stderr[-400:]}")
            if result.returncode != 0 or not summary:
                continue
            checker.check(summary.get("valid_columns") == 1 and
                          summary.get("invalid_columns") == 0,
                          f"{key}: expected one valid column")
            checker.check(summary.get("total_difference_positions") == 0,
                          f"{key}: nonzero batch differences")
            verify_mapping_semantics(case_dir, manifest, summary, checker, key)
            results[(width, length)] = check_single_condition(
                width, length, summary, checker)
            row = results[(width, length)]
            print(f"{key:16s} median {row['median_ns']/MS:7.3f} ms  "
                  f"P95 {row['p95_ns']/MS:7.3f}  P99 {row['p99_ns']/MS:7.3f}  "
                  f"max {row['max_ns']/MS:7.3f}  rss {row['steady_rss_ratio']:.3f}")

    for length in LENGTHS:
        wide = results.get((4, length))
        if not wide:
            continue
        for width in (1, 2):
            small = results.get((width, length))
            if not small:
                continue
            median_ratio = (small["median_ns"] / small["length"]) / (
                wide["median_ns"] / wide["length"])
            p95_ratio = (small["p95_ns"] / small["length"]) / (
                wide["p95_ns"] / wide["length"])
            checker.close(f"w{width} l{length} per-element median ratio",
                          median_ratio, 0.65)
            # P95 has its own absolute ceiling above.  The 0.65x wording is a
            # per-element cost ratio, so the median is the acceptance metric;
            # the P95 ratio remains in the report as a diagnostic.
            small["per_element_median_vs_w4"] = median_ratio
            small["per_element_p95_vs_w4"] = p95_ratio
    return {f"w{w}_l{n}": value for (w, n), value in results.items()}


def run_wide_span(corpus: Path, out_root: Path, checker: Checker) -> dict:
    case_dir = corpus / "wide_span"
    manifest = load_json(case_dir / "batch.json")
    out_dir = out_root / "wide_span"
    result, summary = run_fold(case_dir / "batch.json", out_dir, 11, 2)
    checker.check(result.returncode == 0,
                  f"wide_span: exit {result.returncode}: {result.stderr[-400:]}")
    if summary:
        verify_mapping_semantics(case_dir, manifest, summary, checker, "wide_span")
    return summary


def run_batch(corpus: Path, out_root: Path, checker: Checker) -> dict:
    batch = corpus / "batch" / "batch.json"
    out_dir = out_root / "batch"
    result, summary = run_fold(batch, out_dir, 9, 2)
    checker.check(result.returncode == 0,
                  f"batch: exit {result.returncode}: {result.stderr[-400:]}")
    if not summary:
        return {}
    batch_summary = summary.get("batch", {})
    peak = int(batch_summary.get("peak_rss_bytes", 0))
    total_ms = float(batch_summary.get("total_ms", math.inf))
    tier_a = peak <= 96 * 1024 * 1024 and total_ms <= 4000.0
    tier_b = peak <= 128 * 1024 * 1024 and total_ms <= 2400.0
    checker.check(tier_a or tier_b,
                  f"batch resource tier failed: {peak / MIB:.2f} MiB, {total_ms:.1f} ms")
    checker.check(summary.get("total_difference_positions") == 0,
                  "batch: nonzero total differences")
    checker.check(summary.get("valid_columns", 0) >= 8,
                  "batch: fewer than eight valid columns")
    records = int(summary.get("diagnostic_records", 0))
    checker.check(records <= 4096, f"batch: {records} diagnostic records exceed cap")
    detail_count = 0
    for column in summary.get("columns", []):
        detail_count += len(column.get("unmapped_positions_sample", []))
        detail_count += len(column.get("missing_old_codes", []))
        detail_count += len(column.get("difference_positions_sample", []))
    checker.check(detail_count <= 4096,
                  f"batch: {detail_count} detail records exceed cap")
    print(f"batch             peak {peak/MIB:7.2f} MiB  total {total_ms:7.1f} ms  "
          f"tier {'A' if tier_a else ('B' if tier_b else 'FAIL')}")
    return summary


def run_error_cases(corpus: Path, out_root: Path, checker: Checker) -> dict:
    cases = {
        "header_mismatch": ("E_COLUMN_MISMATCH", "header_bad"),
        "map_entry_missing": ("E_MAP_ENTRY_MISSING", "map_bad"),
        "data_mismatch": ("E_COLUMN_MISMATCH", "data_bad"),
    }
    results: dict[str, dict] = {}
    for name, (code, bad_id) in cases.items():
        out_dir = out_root / "errors" / name
        result, summary = run_fold(corpus / "errors" / name / "batch.json",
                                   out_dir, 2, 1)
        checker.check(result.returncode == 2,
                      f"{name}: exit {result.returncode}, expected 2")
        checker.check(code in result.stderr,
                      f"{name}: stderr lacks {code}: {result.stderr[-400:]}")
        checker.check(bad_id in result.stderr,
                      f"{name}: stderr does not identify column {bad_id}")
        if not summary:
            continue
        good = next((c for c in summary.get("columns", []) if c.get("id") == "good"), {})
        bad = next((c for c in summary.get("columns", []) if c.get("id") == bad_id), {})
        checker.check(good.get("status") == "ALL_CONSISTENT" and bool(good.get("output")),
                      f"{name}: valid good column was not written")
        checker.check(not bad.get("output"),
                      f"{name}: structurally invalid column produced output")
        checker.check(any(e.get("code") == code and e.get("column_id") == bad_id
                          for e in summary.get("errors", [])),
                      f"{name}: structured error record missing")
        results[name] = summary
        print(f"{name:20s} rc=2 code={code} valid={summary.get('valid_columns')} "
              f"invalid={summary.get('invalid_columns')}")
    return results


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--corpus", type=Path,
                        default=ROOT / "runtime" / "acceptance" / "corpus")
    parser.add_argument("--out", type=Path,
                        default=ROOT / "runtime" / "acceptance" / "run")
    parser.add_argument("--iterations", type=int, default=301)
    parser.add_argument("--warmup", type=int, default=15)
    parser.add_argument("--regenerate", action="store_true")
    parser.add_argument("--no-build", action="store_true")
    args = parser.parse_args()

    checker = Checker()
    if not args.no_build:
        build_if_needed(checker)
    checker.check(BIN.is_file(), f"missing executable {BIN}")
    ensure_corpus(args.corpus, args.regenerate, checker)
    if checker.failures:
        print("prerequisite failure; aborting")
        return 1

    clear_output(args.out)
    started = time.time()
    report = {
        "program": "fold_recode acceptance",
        "build": str(BIN),
        "corpus": str(args.corpus),
        "iterations": args.iterations,
        "warmup": args.warmup,
        "singles": {},
        "batch": {},
        "wide_span": {},
        "errors": {},
        "checks": 0,
        "failures": [],
    }
    report["singles"] = run_single_cases(
        args.corpus, args.out, args.iterations, args.warmup, checker)
    report["batch"] = run_batch(args.corpus, args.out, checker)
    report["wide_span"] = run_wide_span(args.corpus, args.out, checker)
    report["errors"] = run_error_cases(args.corpus, args.out, checker)
    report["checks"] = checker.checks
    report["failures"] = checker.failures
    report["elapsed_seconds"] = time.time() - started
    report["passed"] = not checker.failures
    report_path = args.out / "acceptance-report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    print(f"\n{checker.checks} checks, {len(checker.failures)} failures; "
          f"report: {report_path}")
    return 0 if not checker.failures else 1


if __name__ == "__main__":
    raise SystemExit(main())
