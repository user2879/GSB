#!/usr/bin/env python3
"""Run one complete shift profile through the batched gradient ledger."""

import argparse
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from portgrad.engine import run_pipeline


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile-dir", required=True)
    parser.add_argument("--model", required=True)
    parser.add_argument("--out-dir", required=True)
    parser.add_argument("--chunk-windows", type=int, default=2048)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    report = run_pipeline(args.profile_dir, args.model, args.out_dir,
                          chunk_windows=args.chunk_windows)
    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print(
            f"batches={report['batch_count']} windows={report['window_count']} "
            f"throughput={report['throughput_windows_per_second']:.1f} win/s "
            f"peak_rss={report['peak_rss_mib']:.1f} MiB "
            f"elapsed={report['elapsed_seconds']:.3f}s")


if __name__ == "__main__":
    main()
