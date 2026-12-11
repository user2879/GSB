#!/usr/bin/env python3
"""End-to-end acceptance checks for the contour batch kernel.

Checks used by this script map directly to the task's business requirements:
independent expected tables, tiled/block invariance, exact-corner and missing
cell behavior, both memory/throughput profiles, and 1-to-8 level scaling.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path

import numpy as np

from generate_batch import smooth_field, write_batch
from verify_batch import verify


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_BUILD = ROOT / "build"
DEFAULT_WORK = ROOT / "work" / "acceptance"


def run_command(command: list[str], *, capture: bool = True) -> subprocess.CompletedProcess:
    return subprocess.run(
        command,
        cwd=ROOT,
        check=False,
        text=True,
        capture_output=capture,
    )


def build(build_dir: Path) -> None:
    configure = run_command(
        [
            "cmake",
            "-S",
            str(ROOT),
            "-B",
            str(build_dir),
            "-DCMAKE_BUILD_TYPE=Release",
        ]
    )
    if configure.returncode != 0:
        raise RuntimeError("cmake configure failed:\n" + configure.stdout + configure.stderr)
    compile_run = run_command(
        ["cmake", "--build", str(build_dir), "-j", str(os.cpu_count() or 1)]
    )
    if compile_run.returncode != 0:
        raise RuntimeError("cmake build failed:\n" + compile_run.stdout + compile_run.stderr)


def make_edge_batches(work: Path) -> list[Path]:
    edge_dir = work / "edge_exact_missing"
    field = np.array(
        [
            [-1, 0, 1, -9999, -1, 0, 1],
            [-1, 0, 1, -9999, -1, 0, 1],
            [-1, 0, 1, -9999, -1, 0, 1],
            [-1, 0, 1, -9999, -1, 0, 1],
            [-1, 0, 1, -9999, -1, 0, 1],
        ],
        dtype=np.float32,
    )
    write_batch(edge_dir, field, [0.0], missing=-9999.0, name="edge_exact_missing")

    flat_dir = work / "flat_exact"
    flat = np.full((65, 67), np.float32(2.5), dtype=np.float32)
    write_batch(flat_dir, flat, [2.5], name="flat_exact")

    eight_dir = work / "eight_levels_missing"
    y = np.linspace(-1.0, 1.0, 131, dtype=np.float64)[:, None]
    x = np.linspace(-1.0, 1.0, 137, dtype=np.float64)[None, :]
    eight = (0.8 * np.sin(2.0 * np.pi * x) * np.cos(2.0 * np.pi * y)).astype(
        np.float32
    )
    eight[31:39, 43:51] = np.float32(-9999.0)
    eight[70:73, 90:93] = np.float32(np.nan)
    write_batch(
        eight_dir,
        eight,
        [-0.8, -0.6, -0.4, -0.2, 0.0, 0.2, 0.4, 0.6],
        missing=-9999.0,
        name="eight_levels_missing",
    )
    return [edge_dir, flat_dir, eight_dir]


def make_invariance_batches(work: Path) -> tuple[Path, list[Path]]:
    field = smooth_field(97, 101, seed=3)
    levels = [-0.8, -0.3, 0.1, 0.5, 0.85]
    single = work / "invariance_single"
    tiles_a = work / "invariance_tiles_a"
    tiles_b = work / "invariance_tiles_b"
    write_batch(single, field, levels, name="invariance")
    write_batch(
        tiles_a,
        field,
        levels,
        tile_rows=13,
        tile_cols=17,
        name="invariance",
    )
    write_batch(
        tiles_b,
        field,
        levels,
        tile_rows=31,
        tile_cols=7,
        shuffle_cells=True,
        name="invariance",
    )
    return single, [tiles_a, tiles_b]


def make_performance_batches(work: Path) -> tuple[Path, Path, Path]:
    field = smooth_field(2048, 2048)
    one = work / "performance_one"
    four = work / "performance_four"
    eight = work / "performance_eight"
    write_batch(one, field, [0.0], name="performance_one")
    write_batch(
        four,
        field,
        [-0.75, -0.25, 0.25, 0.75],
        name="performance_four",
    )
    write_batch(
        eight,
        field,
        [-0.8, -0.6, -0.4, -0.2, 0.0, 0.2, 0.4, 0.6],
        name="performance_eight",
    )
    return one, four, eight


def digest_tables(output_dir: Path, level_count: int) -> str:
    digest = hashlib.sha256()
    for level in range(level_count):
        digest.update((output_dir / f"level_{level:03d}.csv").read_bytes())
    return digest.hexdigest()


def invoke_kernel(
    executable: Path,
    batch: Path,
    output: Path,
    *,
    threads: int,
    block_rows: int = 0,
    block_cols: int = 0,
) -> dict:
    command = [
        str(executable),
        str(batch),
        str(output),
        "--threads",
        str(threads),
    ]
    if block_rows:
        command += ["--block-rows", str(block_rows)]
    if block_cols:
        command += ["--block-cols", str(block_cols)]
    result = run_command(command)
    if result.returncode != 0:
        raise RuntimeError(
            f"kernel failed ({result.returncode}) for {batch}:\n"
            + result.stdout
            + result.stderr
        )
    return json.loads((output / "batch_summary.json").read_text(encoding="utf-8"))


def timed_kernel(
    executable: Path,
    batch: Path,
    output: Path,
    *,
    threads: int,
    repeats: int,
    time_output: Path,
) -> dict:
    samples = []
    external_rss_kib = []
    for run_index in range(repeats):
        run_output = output.parent / f"{output.name}_run{run_index}"
        if run_output.exists():
            shutil.rmtree(run_output)
        command = [
            "/usr/bin/time",
            "-f",
            "%e %M",
            "-o",
            str(time_output),
            str(executable),
            str(batch),
            str(run_output),
            "--threads",
            str(threads),
            "--quiet",
        ]
        completed = run_command(command)
        if completed.returncode != 0:
            raise RuntimeError(completed.stdout + completed.stderr)
        summary = json.loads(
            (run_output / "batch_summary.json").read_text(encoding="utf-8")
        )
        wall_text, rss_text = time_output.read_text(encoding="utf-8").split()
        samples.append(
            {
                "batch_seconds": float(summary["batch_seconds"]),
                "process_wall_seconds": float(wall_text),
                "summary_peak_rss_mib": float(summary["peak_rss_mib"]),
                "external_peak_rss_mib": float(rss_text) / 1024.0,
                "throughput_cells_per_second": float(
                    summary["throughput_cells_per_second"]
                ),
                "total_intersections": int(summary["total_intersections"]),
                "level_counts": [
                    int(item["intersections"])
                    for item in summary["level_counts"]
                ],
            }
        )
    median_seconds = statistics.median(
        sample["batch_seconds"] for sample in samples
    )
    cells = 2047.0 * 2047.0
    return {
        "samples": samples,
        "median_batch_seconds": median_seconds,
        "median_throughput_cells_per_second": cells / median_seconds,
        "max_peak_rss_mib": max(
            max(sample["summary_peak_rss_mib"], sample["external_peak_rss_mib"])
            for sample in samples
        ),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", default=str(DEFAULT_BUILD))
    parser.add_argument("--work-dir", default=str(DEFAULT_WORK))
    parser.add_argument("--threads", type=int, default=min(16, os.cpu_count() or 1))
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--skip-performance", action="store_true")
    parser.add_argument("--no-build", action="store_true")
    args = parser.parse_args()

    build_dir = Path(args.build_dir)
    work = Path(args.work_dir)
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True, exist_ok=True)

    checks: list[dict] = []

    def check(name: str, condition: bool, detail: object = "") -> None:
        checks.append({"name": name, "ok": bool(condition), "detail": detail})
        status = "PASS" if condition else "FAIL"
        print(f"[{status}] {name}: {detail}")

    if not args.no_build:
        build(build_dir)
    executable = build_dir / "contour_batch"
    if not executable.is_file():
        raise RuntimeError(f"missing executable: {executable}")

    unit = run_command(["ctest", "--test-dir", str(build_dir), "--output-on-failure"])
    check("unit_tests", unit.returncode == 0, unit.stdout.strip())

    edge_batches = make_edge_batches(work)
    for batch in edge_batches:
        output = work / f"{batch.name}.out"
        summary = invoke_kernel(
            executable, batch, output, threads=min(args.threads, 8), block_cols=7
        )
        verification = verify(batch, output, 0.0)
        check(
            f"expected_table:{batch.name}",
            verification["ok"],
            {
                "rows": verification["rows"],
                "missing_cells": verification["missing_cell_count"],
                "mismatches": verification["mismatch_count"],
            },
        )
        check(
            f"summary_count:{batch.name}",
            int(summary["total_intersections"]) == verification["rows"],
            int(summary["total_intersections"]),
        )

    single, tiled = make_invariance_batches(work)
    single_output = work / "invariance_single.out"
    single_summary = invoke_kernel(
        executable,
        single,
        single_output,
        threads=max(1, min(args.threads, 3)),
        block_rows=7,
        block_cols=11,
    )
    baseline_digest = digest_tables(single_output, int(single_summary["level_count"]))
    for index, batch in enumerate(tiled):
        output = work / f"invariance_tiles_{index}.out"
        summary = invoke_kernel(
            executable,
            batch,
            output,
            threads=max(1, min(args.threads, 5 + index * 2)),
            block_rows=3 + index * 8,
            block_cols=13 - index * 5,
        )
        verification = verify(batch, output, 0.0)
        same_tables = digest_tables(output, int(summary["level_count"])) == baseline_digest
        same_counts = (
            summary["total_intersections"] == single_summary["total_intersections"]
            and summary["level_counts"] == single_summary["level_counts"]
            and summary["missing_cell_count"] == single_summary["missing_cell_count"]
        )
        check(
            f"invariance:{batch.name}",
            verification["ok"] and same_tables and same_counts,
            {"same_tables": same_tables, "same_counts": same_counts},
        )

    performance = None
    if not args.skip_performance:
        one, four, eight = make_performance_batches(work)
        one_perf = timed_kernel(
            executable,
            one,
            work / "performance_one.out",
            threads=args.threads,
            repeats=args.runs,
            time_output=work / "time_one.txt",
        )
        four_perf = timed_kernel(
            executable,
            four,
            work / "performance_four.out",
            threads=args.threads,
            repeats=args.runs,
            time_output=work / "time_four.txt",
        )
        eight_perf = timed_kernel(
            executable,
            eight,
            work / "performance_eight.out",
            threads=args.threads,
            repeats=args.runs,
            time_output=work / "time_eight.txt",
        )

        throughput = four_perf["median_throughput_cells_per_second"]
        elapsed = four_perf["median_batch_seconds"]
        rss = four_perf["max_peak_rss_mib"]
        profile_384 = throughput >= 2.5e7 and elapsed <= 26.0 and rss <= 384.0
        profile_256 = throughput >= 1.8e7 and elapsed <= 36.0 and rss <= 256.0
        check(
            "profile_384MiB",
            profile_384,
            {"throughput": throughput, "seconds": elapsed, "rss_mib": rss},
        )
        check(
            "profile_256MiB",
            profile_256,
            {"throughput": throughput, "seconds": elapsed, "rss_mib": rss},
        )
        level_ratio = (
            eight_perf["median_batch_seconds"]
            / one_perf["median_batch_seconds"]
        )
        check("level_scaling_1_to_8", level_ratio <= 3.2, level_ratio)

        four_output = work / "performance_four.out_run0"
        verification = verify(four, four_output, 0.0)
        check(
            "performance_expected_table",
            verification["ok"],
            {
                "rows": verification["rows"],
                "mismatches": verification["mismatch_count"],
            },
        )
        one_output = work / "performance_one.out_run0"
        eight_output = work / "performance_eight.out_run0"
        one_verify = verify(one, one_output, 0.0)
        eight_verify = verify(eight, eight_output, 0.0)
        check(
            "scaling_expected_tables",
            one_verify["ok"] and eight_verify["ok"],
            {
                "one_rows": one_verify["rows"],
                "eight_rows": eight_verify["rows"],
            },
        )
        performance = {
            "one": one_perf,
            "four": four_perf,
            "eight": eight_perf,
            "level_ratio": level_ratio,
            "profile_384MiB": profile_384,
            "profile_256MiB": profile_256,
        }

    ok = all(item["ok"] for item in checks)
    result = {
        "ok": ok,
        "generated_at_unix": time.time(),
        "threads": args.threads,
        "runs": args.runs,
        "checks": checks,
        "performance": performance,
    }
    (work / "acceptance-result.json").write_text(
        json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    print(f"ACCEPTANCE_{'OK' if ok else 'FAIL'} checks={len(checks)}")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
