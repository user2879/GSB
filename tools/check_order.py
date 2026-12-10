#!/usr/bin/env python3
"""Verify that kernel outputs are invariant to input row order.

The checker creates deterministic shuffled copies of the observation and
reference CSV files, runs the kernel into temporary directories, and compares
the five machine-readable CSV outputs with a canonical-order run.
"""

from __future__ import annotations

import argparse
import csv
import random
import subprocess
import sys
import tempfile
from pathlib import Path


OUTPUT_FILES = [
    "batch_estimates.csv",
    "daily_series.csv",
    "resample_list.csv",
    "ranking.csv",
    "events.csv",
]


def shuffle_csv(source: Path, destination: Path, seed: int) -> int:
    with source.open("r", encoding="utf-8-sig", newline="") as handle:
        rows = list(csv.reader(handle))
    if not rows:
        raise ValueError(f"empty CSV: {source}")
    header, data = rows[0], rows[1:]
    random.Random(seed).shuffle(data)
    destination.parent.mkdir(parents=True, exist_ok=True)
    with destination.open("w", encoding="utf-8", newline="") as handle:
        writer = csv.writer(handle, lineterminator="\n")
        writer.writerow(header)
        writer.writerows(data)
    return len(data)


def run_kernel(kernel: Path, observations: Path, reference: Path, output_dir: Path) -> subprocess.CompletedProcess[str]:
    command = [
        str(kernel),
        "--observations", str(observations),
        "--reference", str(reference),
        "--output-dir", str(output_dir),
    ]
    return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)


def compare_outputs(baseline: Path, candidate: Path) -> list[str]:
    differences: list[str] = []
    for name in OUTPUT_FILES:
        left = baseline / name
        right = candidate / name
        if not left.is_file():
            differences.append(f"baseline missing {name}")
        elif not right.is_file():
            differences.append(f"shuffled run missing {name}")
        elif left.read_bytes() != right.read_bytes():
            differences.append(name)
    return differences


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--observations", required=True, type=Path)
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--baseline-output", required=True, type=Path)
    parser.add_argument("--kernel", type=Path,
                        default=Path(__file__).resolve().parents[1] / "build" / "seedlab-kernel")
    parser.add_argument("--seeds", default="29,31337",
                        help="comma-separated deterministic shuffle seeds")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    seeds = [int(value.strip()) for value in args.seeds.split(",") if value.strip()]
    if not args.kernel.is_file():
        print(f"FAIL: kernel not found: {args.kernel}", file=sys.stderr)
        return 2

    failures = 0
    with tempfile.TemporaryDirectory(prefix="seedlab-order-") as temporary:
        root = Path(temporary)
        for seed in seeds:
            case_dir = root / f"seed-{seed}"
            shuffled_observations = case_dir / "observations_shuffled.csv"
            shuffled_reference = case_dir / "reference_shuffled.csv"
            output_dir = case_dir / "output"
            observation_count = shuffle_csv(args.observations, shuffled_observations, seed)
            reference_count = shuffle_csv(args.reference, shuffled_reference, seed + 1000003)
            completed = run_kernel(args.kernel, shuffled_observations, shuffled_reference, output_dir)
            print(f"order seed={seed}: shuffled observations={observation_count} references={reference_count}")
            if completed.returncode != 0:
                failures += 1
                print(completed.stdout)
                print(completed.stderr, file=sys.stderr)
                print(f"FAIL: kernel exited {completed.returncode} for seed {seed}")
                continue
            differences = compare_outputs(args.baseline_output, output_dir)
            if differences:
                failures += 1
                print(f"FAIL: output differs for seed {seed}: {', '.join(differences)}")
                for name in differences:
                    baseline_file = args.baseline_output / name
                    candidate_file = output_dir / name
                    if baseline_file.is_file() and candidate_file.is_file():
                        print(f"  first difference in {name}:")
                        baseline_lines = baseline_file.read_text(encoding="utf-8").splitlines()
                        candidate_lines = candidate_file.read_text(encoding="utf-8").splitlines()
                        for index, (left, right) in enumerate(zip(baseline_lines, candidate_lines), start=1):
                            if left != right:
                                print(f"    line {index}\n      baseline: {left[:300]}\n      shuffled: {right[:300]}")
                                break
            else:
                print(f"PASS: all canonical CSV outputs identical for seed {seed}")

    if failures:
        print("ORDER INVARIANCE FAILED", file=sys.stderr)
        return 1
    print("ORDER INVARIANCE PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
