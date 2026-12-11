#!/usr/bin/env python3
"""End-to-end acceptance for the mycology batch kernel.

The script builds the project, runs GoogleTest, independently verifies several
edge corpora, compares byte/result identity across feed boundaries and reuses
one process for repeated batches, then measures the required 4000-image load.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
BIN = BUILD / "myco_batch"
DATA = ROOT / "work" / "acceptance-data"
RESULT = ROOT / "work" / "acceptance-result.json"


@dataclass
class Check:
    name: str
    ok: bool
    detail: str


def run(cmd: Sequence[str], cwd: Path = ROOT, check: bool = True) -> Tuple[float, str, str]:
    started = time.perf_counter()
    process = subprocess.run(
        [str(part) for part in cmd],
        cwd=cwd,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    elapsed = time.perf_counter() - started
    if check and process.returncode != 0:
        raise RuntimeError(
            f"command failed ({process.returncode}): {' '.join(map(str, cmd))}\n"
            f"stdout:\n{process.stdout}\nstderr:\n{process.stderr}"
        )
    return elapsed, process.stdout, process.stderr


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        while True:
            block = handle.read(1 << 20)
            if not block:
                break
            digest.update(block)
    return digest.hexdigest()


def summary_of(path: Path) -> Dict[str, object]:
    return json.loads((path / "summary.json").read_text(encoding="utf-8"))


def output_hashes(path: Path) -> Dict[str, str]:
    names = (
        "regions.jsonl",
        "recheck.tsv",
        "recheck_grouped.tsv",
        "daily_recheck.tsv",
        "unjudgeable.tsv",
    )
    return {name: sha256(path / name) for name in names}


def verify(batch: Path, out: Path) -> str:
    _, stdout, _ = run(
        [sys.executable, ROOT / "tools" / "verify_batch.py", batch, "--out", out]
    )
    return stdout.strip()


def analyze(batch: Path, out: Path, chunk: str, extra: Sequence[str] = ()) -> Tuple[float, str, Dict[str, object]]:
    elapsed, stdout, _ = run(
        [BIN, "analyze", batch, "--out", out, "--chunk-size", chunk, *extra]
    )
    return elapsed, stdout.strip(), summary_of(out)


def performance_tier(elapsed_s: float, peak_mib: int) -> Optional[str]:
    if elapsed_s <= 6.0 and peak_mib <= 96:
        return "6s/96MiB"
    if elapsed_s <= 3.5 and peak_mib <= 224:
        return "3.5s/224MiB"
    return None


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--quick", action="store_true", help="skip the 4000-image stress batch")
    parser.add_argument("--keep-data", action="store_true", help="reuse existing stress batch")
    args = parser.parse_args(argv)

    checks: List[Check] = []
    DATA.mkdir(parents=True, exist_ok=True)

    if not args.no_build:
        run(["cmake", "-S", ROOT, "-B", BUILD, "-DCMAKE_BUILD_TYPE=Release"])
        run(["cmake", "--build", BUILD, "-j", str(os.cpu_count() or 4)])
        checks.append(Check("release_build", True, str(BUILD)))

    elapsed, stdout, _ = run(["ctest", "--test-dir", BUILD, "--output-on-failure"])
    checks.append(Check("unit_tests", "100% tests passed" in stdout, f"{elapsed:.3f}s"))

    # Edge corpus: flat, one-pixel, low-count, all-background, malformed lengths,
    # out-of-range ids and enough invalid details to trigger fixed truncation.
    smoke = DATA / "smoke.gsb"
    run([BIN, "make", smoke, "--images", "6", "--side", "64", "--regions", "8",
         "--sheds", "3", "--batches", "2", "--edge-cases", "--seed", "11"])
    _, smoke_stdout, smoke_summary = analyze(smoke, DATA / "smoke-out", "37")
    smoke_verify = verify(smoke, DATA / "smoke-out")
    checks.append(Check("edge_corpus_independent_verify", True, smoke_verify))
    checks.append(
        Check(
            "invalid_counts_and_fixed_truncation",
            int(smoke_summary["invalid_details_written"]) == 64
            and int(smoke_summary["invalid_details_truncated"]) > 0
            and int(smoke_summary["partitions_out_of_range"]) > 64
            and int(smoke_summary["image_records_judgeable"])
            + int(smoke_summary["image_records_unjudgeable"])
            == int(smoke_summary["image_records"]),
            f"invalid={smoke_summary['invalid_records_total']} "
            f"written={smoke_summary['invalid_details_written']} "
            f"truncated={smoke_summary['invalid_details_truncated']}",
        )
    )

    single = DATA / "single64.gsb"
    run([BIN, "make", single, "--images", "1", "--side", "64", "--regions", "3",
         "--seed", "12"])
    _, _, single_summary = analyze(single, DATA / "single-out", "1MiB")
    single_verify = verify(single, DATA / "single-out")
    checks.append(
        Check(
            "single_64x64_batch",
            int(single_summary["image_records"]) == 1
            and int(single_summary["distribution_records"]) == 3,
            single_verify,
        )
    )

    mixed = DATA / "mixed.gsb"
    run([BIN, "make", mixed, "--images", "20", "--side-min", "64", "--side-max", "192",
         "--regions", "12", "--sheds", "4", "--batches", "3", "--seed", "13"])
    mixed_runs: List[Dict[str, object]] = []
    for chunk in ("1", "37", "257", "4MiB", "64MiB"):
        _, _, summary = analyze(mixed, DATA / f"mixed-{chunk}", chunk)
        mixed_runs.append(summary)
        verify(mixed, DATA / f"mixed-{chunk}")
    reference_hash = str(mixed_runs[0]["distribution_hash"])
    recheck_hash = str(mixed_runs[0]["recheck_hash"])
    invariant = all(
        str(item["distribution_hash"]) == reference_hash
        and str(item["recheck_hash"]) == recheck_hash
        for item in mixed_runs
    )
    checks.append(
        Check(
            "chunk_boundary_invariance",
            invariant,
            f"chunks=1,37,257,4MiB,64MiB hash={mixed_runs[0]['distribution_hash_hex']}",
        )
    )
    baseline_hashes = output_hashes(DATA / "mixed-1")
    files_equal = all(
        output_hashes(DATA / f"mixed-{chunk}") == baseline_hashes
        for chunk in ("37", "257", "4MiB", "64MiB")
    )
    checks.append(Check("chunk_boundary_output_bytes", files_equal, "all tables byte-identical"))

    # Same process: single image, a different batch, then the same image again.
    state_base = DATA / "state-runs"
    if state_base.exists():
        shutil.rmtree(state_base)
    _, state_stdout, _ = run(
        [BIN, "analyze", single, smoke, single, "--out-base", state_base,
         "--chunk-size", "37"]
    )
    run_hashes = []
    run_current_rss = []
    for run_index in range(1, 4):
        run_dir = state_base / f"RUN-{run_index:04d}"
        summary = summary_of(run_dir)
        run_hashes.append(
            (
                summary["distribution_hash"],
                summary["recheck_hash"],
                summary["invalid_hash"],
            )
        )
        run_current_rss.append(int(summary["current_rss_kib"]))
    state_ok = run_hashes[0] == run_hashes[2]
    isolated_single = summary_of(DATA / "single-out")
    state_ok = state_ok and run_hashes[0] == (
        isolated_single["distribution_hash"],
        isolated_single["recheck_hash"],
        isolated_single["invalid_hash"],
    )
    state_ok = state_ok and (max(run_current_rss) - min(run_current_rss) <= 16 * 1024)
    checks.append(
        Check(
            "reuse_without_state_leak",
            state_ok,
            "single/smoke/single hashes match; current RSS KiB="
            + ",".join(map(str, run_current_rss)),
        )
    )

    if not args.quick:
        stress = DATA / "stress4000.gsb"
        if not (args.keep_data and stress.exists()):
            run([BIN, "make", stress, "--images", "4000", "--side", "512",
                 "--regions", "24", "--sheds", "8", "--batches", "4", "--seed", "20261212"])
        stress_results: Dict[str, Dict[str, object]] = {}
        stress_files: Dict[str, Dict[str, str]] = {}
        for chunk, label in (("4MiB", "4m"), ("64MiB", "64m")):
            elapsed, stdout, summary = analyze(stress, DATA / f"stress-out-{label}", chunk)
            tier = performance_tier(elapsed, int(summary["peak_rss_mib"]))
            checks.append(
                Check(
                    f"performance_{label}",
                    tier is not None and int(summary["image_records"]) >= 4000,
                    f"elapsed={elapsed:.3f}s peak_rss={summary['peak_rss_mib']}MiB "
                    f"partitions={summary['partition_records_total']} tier={tier}",
                )
            )
            stress_results[label] = summary
            stress_files[label] = output_hashes(DATA / f"stress-out-{label}")
        same_hash = (
            stress_results["4m"]["distribution_hash"]
            == stress_results["64m"]["distribution_hash"]
            and stress_results["4m"]["recheck_hash"]
            == stress_results["64m"]["recheck_hash"]
            and stress_files["4m"] == stress_files["64m"]
        )
        checks.append(
            Check("stress_boundary_invariance", same_hash,
                  f"hash={stress_results['4m']['distribution_hash_hex']}")
        )
        checks.append(
            Check(
                "stress_granularity_preserved",
                int(stress_results["4m"]["partition_records_total"]) == 4000 * 24
                and int(stress_results["4m"]["distribution_records"]) == 4000 * 24,
                f"partitions={stress_results['4m']['partition_records_total']}",
            )
        )

    result = {
        "generated_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "quick": args.quick,
        "checks": [asdict(check) for check in checks],
        "ok": all(check.ok for check in checks),
    }
    RESULT.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    for check in checks:
        print(f"{'PASS' if check.ok else 'FAIL'} {check.name}: {check.detail}")
    print(f"ACCEPTANCE {'OK' if result['ok'] else 'FAILED'} result={RESULT}")
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"ACCEPTANCE_ERROR {exc}", file=sys.stderr)
        raise SystemExit(2)
