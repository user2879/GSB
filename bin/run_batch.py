#!/usr/bin/env python3
"""Run one end-to-end batched inference pass for a corpus profile."""

import argparse
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from spectral.pipeline import run_pipeline


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile-dir", required=True)
    parser.add_argument("--model", required=True)
    parser.add_argument("--batch-size", type=int, required=True)
    parser.add_argument("--out-dir", required=True)
    args = parser.parse_args()

    report = run_pipeline(
        args.profile_dir, args.model, args.batch_size, args.out_dir
    )
    print(
        f"batch={report['batch_size']} "
        f"throughput={report['throughput_windows_per_second']:.1f} win/s "
        f"peak_rss={report['peak_rss_mib']:.1f} MiB "
        f"elapsed={report['elapsed_seconds']:.3f}s"
    )


if __name__ == "__main__":
    main()
