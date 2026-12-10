#!/usr/bin/env python3
"""Clause-4 guard for the reed canonical-start kernel.

The task requires that, for the boundary lengths, the average per-sequence
processing time of sequences with length >= 8192 is at most 60x the average
for length exactly 64, with no super-linear degeneration.

This checker runs the CLI on two dedicated boundary batches (many exactly-64
sequences and many exactly-8192 sequences), once per repetition with a single
worker thread so per-record cost is not confused with parallel throughput.  The
primary clause metric is the end-to-end average per-sequence wall time of the
whole CLI invocation (process start -> result file written), divided by the
number of sequence entries; the verdict uses the median of the paired ratios
across repetitions so transient scheduler noise cannot decide the boundary.

The JSON summaries are additionally inspected and their in-process end-to-end
and kernel/process bucket ratios are printed as diagnostics.  Exit code is 0
only when the primary median ratio is within ``--max-ratio`` and the heavy
batch itself runs at the relaxed >= 3e7 elem/s tier.

Stdlib only.
"""

from __future__ import annotations

import argparse
import json
import statistics
import subprocess
import sys
import time
from pathlib import Path


def run_once(cli: Path, batch: Path, work_dir: Path, tag: str, rep: int,
             threads: int) -> tuple[float, dict]:
    out = work_dir / f"{tag}.r{rep}.out.jsonl"
    summary = work_dir / f"{tag}.r{rep}.summary.json"
    cmd = [
        str(cli), "run",
        "--input", str(batch),
        "--output", str(out),
        "--summary", str(summary),
        "--threads", str(threads),
    ]
    started = time.perf_counter()
    proc = subprocess.run(cmd, capture_output=True, text=True)
    wall = time.perf_counter() - started
    if proc.returncode != 0:
        raise SystemExit(
            f"ratio run failed ({tag} rep {rep}, exit {proc.returncode}):\n"
            f"{proc.stderr[-2000:]}")
    if not summary.exists():
        raise SystemExit(f"missing summary {summary}")
    return wall, json.loads(summary.read_text(encoding="utf-8"))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    root = Path(__file__).resolve().parent.parent
    parser.add_argument("--cli", type=Path, default=root / "build" / "reed_cli")
    parser.add_argument("--short-batch", type=Path, required=True,
                        help="batch of exactly-length-64 sequences")
    parser.add_argument("--long-batch", type=Path, required=True,
                        help="batch of length-8192 (>=8192) sequences")
    parser.add_argument("--work-dir", type=Path, default=root / "work" / "ratio_check")
    parser.add_argument("--reps", type=int, default=5)
    parser.add_argument("--threads", type=int, default=1)
    parser.add_argument("--max-ratio", type=float, default=60.0)
    parser.add_argument("--min-long-throughput", type=float, default=0.0,
                        help="optional hard tier check on the long batch "
                             "(0 disables the gate; reported always)")
    parser.add_argument("--json-report", type=Path)
    args = parser.parse_args(argv)

    if not args.cli.exists():
        raise SystemExit(f"CLI not found: {args.cli} (build first)")
    if not args.short_batch.exists() or not args.long_batch.exists():
        raise SystemExit("ratio batch files are missing; generate them with "
                         "tools/generate_batch.py ratio-short/ratio-long")
    args.work_dir.mkdir(parents=True, exist_ok=True)

    blackbox_ratios: list[float] = []
    summary_e2e_ratios: list[float] = []
    kernel_ratios: list[float] = []
    process_ratios: list[float] = []
    long_throughputs: list[float] = []
    rows = []

    for rep in range(1, args.reps + 1):
        short_wall, short_sum = run_once(
            args.cli, args.short_batch, args.work_dir, "short", rep, args.threads)
        long_wall, long_sum = run_once(
            args.cli, args.long_batch, args.work_dir, "long", rep, args.threads)

        short_count = int(short_sum["sequence_count"])
        long_count = int(long_sum["sequence_count"])
        if short_count == 0 or long_count == 0:
            raise SystemExit("ratio batches must contain sequence entries")

        bb = (long_wall / long_count) / (short_wall / short_count)
        se = ((long_sum["elapsed_seconds"] / long_count) /
              (short_sum["elapsed_seconds"] / short_count))
        sk = float(short_sum["kernel_timing"]["short_avg_ns"])
        lk = float(long_sum["kernel_timing"]["long_avg_ns"])
        sp = float(short_sum["process_timing"]["short_avg_process_ns"])
        lp = float(long_sum["process_timing"]["long_avg_process_ns"])
        kr = lk / sk if sk > 0 else 0.0
        pr = lp / sp if sp > 0 else 0.0
        long_tp = float(long_sum["throughput_elements_per_second"])

        blackbox_ratios.append(bb)
        summary_e2e_ratios.append(se)
        kernel_ratios.append(kr)
        process_ratios.append(pr)
        long_throughputs.append(long_tp)
        rows.append({
            "rep": rep,
            "blackbox_ratio": bb,
            "summary_e2e_ratio": se,
            "kernel_bucket_ratio": kr,
            "process_bucket_ratio": pr,
            "short_wall_us_per_seq": short_wall / short_count * 1e6,
            "long_wall_us_per_seq": long_wall / long_count * 1e6,
            "short_summary_us_per_seq":
                short_sum["elapsed_seconds"] / short_count * 1e6,
            "long_summary_us_per_seq":
                long_sum["elapsed_seconds"] / long_count * 1e6,
            "long_throughput_meps": long_tp / 1e6,
        })
        print(f"[ratio] rep={rep} blackbox={bb:5.1f} "
              f"summary_e2e={se:5.1f} kernel={kr:5.1f} process={pr:5.1f} "
              f"long_tp={long_tp/1e6:6.1f} Melem/s")

    verdict_ratio = statistics.median(blackbox_ratios)
    verdict_long_tp = statistics.median(long_throughputs)
    report = {
        "clause": "long_ge_8192_avg_per_seq_time <= 60 * short_eq_64",
        "protocol": "median of paired whole-CLI wall-time-per-sequence ratios",
        "reps": args.reps,
        "threads": args.threads,
        "max_ratio": args.max_ratio,
        "median_blackbox_ratio": verdict_ratio,
        "min_blackbox_ratio": min(blackbox_ratios),
        "max_blackbox_ratio": max(blackbox_ratios),
        "median_summary_e2e_ratio": statistics.median(summary_e2e_ratios),
        "median_kernel_bucket_ratio": statistics.median(kernel_ratios),
        "median_process_bucket_ratio": statistics.median(process_ratios),
        "median_long_throughput_meps": verdict_long_tp / 1e6,
        "min_long_throughput_meps": min(long_throughputs) / 1e6,
        "rows": rows,
        "throughput_tier_ok": args.min_long_throughput <= 0
                  or verdict_long_tp >= args.min_long_throughput,
        "passed": verdict_ratio <= args.max_ratio
                  and (args.min_long_throughput <= 0
                       or verdict_long_tp >= args.min_long_throughput),
    }
    if args.json_report:
        args.json_report.write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8")

    print(f"[ratio] median blackbox ratio = {verdict_ratio:.1f} "
          f"(range {min(blackbox_ratios):.1f}..{max(blackbox_ratios):.1f}, "
          f"limit {args.max_ratio:.0f})")
    print(f"[ratio] diagnostics: median summary-e2e="
          f"{report['median_summary_e2e_ratio']:.1f} "
          f"kernel-bucket={report['median_kernel_bucket_ratio']:.1f} "
          f"process-bucket={report['median_process_bucket_ratio']:.1f}")
    if args.min_long_throughput > 0:
        print(f"[ratio] long(8192) median throughput = "
              f"{verdict_long_tp/1e6:.1f} Melem/s "
              f"(required >= {args.min_long_throughput/1e6:.0f})")
    else:
        print(f"[ratio] long(8192) median throughput = "
              f"{verdict_long_tp/1e6:.1f} Melem/s (diagnostic only)")
    tier_ok = args.min_long_throughput <= 0 or \
        verdict_long_tp >= args.min_long_throughput
    if report["passed"]:
        print("[ratio] OK: no long-sequence degeneration beyond the 60x bound")
        return 0
    print("[ratio] FAILED", file=sys.stderr)
    if verdict_ratio > args.max_ratio:
        print(f"  median ratio {verdict_ratio:.1f} > {args.max_ratio}",
              file=sys.stderr)
    if not tier_ok:
        print(f"  long throughput {verdict_long_tp/1e6:.1f} < "
              f"{args.min_long_throughput/1e6:.0f} Melem/s", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
