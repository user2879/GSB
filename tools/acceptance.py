#!/usr/bin/env python3
"""End-to-end acceptance for correctness, determinism and resource limits."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Sequence


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
BINARY = BUILD / "strain_screen"
WORK = ROOT / "work"


def run(command: Sequence[str], cwd: Path = ROOT) -> dict[str, object]:
    started = time.perf_counter()
    process = subprocess.run(
        [str(item) for item in command],
        cwd=cwd,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    elapsed_ms = (time.perf_counter() - started) * 1000.0
    if process.returncode != 0:
        raise RuntimeError(
            f"command failed ({process.returncode}): {' '.join(map(str, command))}\n"
            f"stdout:\n{process.stdout}\nstderr:\n{process.stderr}"
        )
    return {
        "command": " ".join(map(str, command)),
        "stdout": process.stdout.strip(),
        "stderr": process.stderr.strip(),
        "external_wall_ms": elapsed_ms,
    }


def reset_dir(path: Path) -> None:
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True, exist_ok=True)


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def add_check(checks: list[dict[str, object]], name: str, ok: bool, detail: str) -> None:
    checks.append({"name": name, "ok": bool(ok), "detail": detail})
    if not ok:
        raise AssertionError(f"{name}: {detail}")


def screen(corpus: Path, out: Path, quiet: bool = True) -> tuple[dict[str, object], dict]:
    reset_dir(out)
    command = [
        BINARY,
        "screen",
        "--strains",
        corpus / "strains.tsv",
        "--intervals",
        corpus / "intervals.tsv",
        "--targets",
        corpus / "targets.tsv",
        "--out",
        out,
        "--batch-id",
        corpus.name,
    ]
    if quiet:
        command.append("--quiet")
    execution = run(command)
    summary = json.loads((out / "summary.json").read_text(encoding="utf-8"))
    return execution, summary


def verify(results: Sequence[Path], reference: Path) -> str:
    command = [sys.executable, ROOT / "tools" / "verify_results.py", "--reference", reference]
    for result in results:
        command.extend(["--results", result])
    execution = run(command)
    return str(execution["stdout"]).splitlines()[-1]


def performance_check(name: str, summary: dict, external_wall_ms: float,
                      max_ms: float, max_mib: float) -> dict[str, object]:
    self_ms = float(summary["batch_elapsed_ms"])
    peak_mib = float(summary["peak_rss_mib"])
    ok = self_ms <= max_ms and external_wall_ms <= max_ms and peak_mib <= max_mib
    return {
        "name": name,
        "ok": ok,
        "batch_ms": round(self_ms, 3),
        "external_wall_ms": round(external_wall_ms, 3),
        "peak_rss_mib": round(peak_mib, 3),
        "limits": {"batch_ms": max_ms, "peak_rss_mib": max_mib},
    }


def main(argv: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--quick", action="store_true", help="skip the upper-size tier")
    args = parser.parse_args(argv)

    WORK.mkdir(exist_ok=True)
    checks: list[dict[str, object]] = []
    tiers: dict[str, dict[str, object]] = {}
    result: dict[str, object] = {
        "schema": "strain_screen.acceptance.v1",
        "quick": args.quick,
        "checks": checks,
        "tiers": tiers,
    }

    if not args.skip_build:
        run(["cmake", "-S", ROOT, "-B", BUILD, "-DCMAKE_BUILD_TYPE=Release"])
        run(["cmake", "--build", BUILD, "-j", str(os.cpu_count() or 1)])
        add_check(checks, "release_build", True, str(BUILD))
    if not BINARY.exists():
        raise RuntimeError(f"missing binary: {BINARY}; run without --skip-build")

    test_execution = run(["ctest", "--test-dir", BUILD, "--output-on-failure"])
    add_check(checks, "unit_tests", True,
              f"{test_execution['external_wall_ms']:.1f} ms")

    tier_limits = {
        "tiny": (40.0, 64.0),
        "medium": (4500.0, 256.0),
        "large": (18000.0, 448.0),
    }
    tiers_to_run = ["tiny", "medium"] if args.quick else ["tiny", "medium", "large"]
    for tier in tiers_to_run:
        corpus_dir = WORK / "corpus" / tier
        out_dir = WORK / "results" / tier
        reset_dir(corpus_dir)
        run([sys.executable, ROOT / "tools" / "generate_corpus.py",
             "--tier", tier, "--out", corpus_dir])
        execution, summary = screen(corpus_dir, out_dir)
        verification = verify([out_dir], corpus_dir / "reference.tsv")
        add_check(checks, f"{tier}_independent_reference", True, verification)
        performance = performance_check(
            tier, summary, float(execution["external_wall_ms"]), *tier_limits[tier]
        )
        add_check(
            checks,
            f"{tier}_performance",
            bool(performance["ok"]),
            f"batch_ms={performance['batch_ms']} external_wall_ms={performance['external_wall_ms']} "
            f"peak_rss_mib={performance['peak_rss_mib']} limits={performance['limits']}",
        )
        expected = json.loads((corpus_dir / "manifest.json").read_text(encoding="utf-8"))
        add_check(
            checks,
            f"{tier}_counts",
            summary["processed_strain_count"] == expected["strain_count"]
            and summary["processed_interval_count"] == expected["interval_count"]
            and summary["silently_skipped_strain_count"] == 0,
            f"strains={summary['processed_strain_count']}/{expected['strain_count']} "
            f"intervals={summary['processed_interval_count']}/{expected['interval_count']}",
        )
        performance["verification"] = verification
        tiers[tier] = performance

    edge_corpus = WORK / "corpus" / "edge"
    edge_out = WORK / "results" / "edge"
    reset_dir(edge_corpus)
    run([sys.executable, ROOT / "tools" / "generate_corpus.py",
         "--tier", "edge", "--out", edge_corpus])
    _, edge_summary = screen(edge_corpus, edge_out)
    edge_verification = verify([edge_out], edge_corpus / "reference.tsv")
    required_statuses = {
        "empty_intervals",
        "single_interval",
        "all_duplicate_intervals",
        "duplicate_intervals",
        "normal",
    }
    got_statuses = {key for key, value in edge_summary["status_counts"].items() if value}
    add_check(checks, "edge_reference", True, edge_verification)
    add_check(checks, "edge_statuses", required_statuses <= got_statuses,
              f"got={sorted(got_statuses)}")
    add_check(checks, "edge_no_silent_skip",
              edge_summary["silently_skipped_strain_count"] == 0
              and edge_summary["no_silent_skip"] is True,
              f"processed={edge_summary['processed_strain_count']} "
              f"declared={edge_summary['declared_strain_count']}")

    query_execution = run([BINARY, "query", "--results", edge_out,
                           "--strain-id", "E00_EMPTY"])
    empty_query = json.loads(str(query_execution["stdout"]).splitlines()[-1])
    add_check(checks, "direct_lookup_empty",
              empty_query["status"] == "empty_intervals"
              and empty_query["intersection_cardinality"] == 0
              and empty_query["candidate_target_ids"] == [],
              f"status={empty_query['status']} cardinality={empty_query['intersection_cardinality']}")

    medium_dir = WORK / "corpus" / "medium"
    medium_out = WORK / "results" / "medium"
    reverse_dir = WORK / "corpus" / "medium-reverse"
    reverse_out = WORK / "results" / "medium-reverse"
    reset_dir(reverse_dir)
    run([sys.executable, ROOT / "tools" / "generate_corpus.py",
         "--tier", "medium", "--out", reverse_dir, "--order", "reverse"])
    screen(reverse_dir, reverse_out)
    reverse_verification = verify([reverse_out], medium_dir / "reference.tsv")
    identical = (
        sha256_file(medium_out / "strains.tsv") == sha256_file(reverse_out / "strains.tsv")
        and sha256_file(medium_out / "strains.jsonl") == sha256_file(reverse_out / "strains.jsonl")
    )
    add_check(checks, "reverse_order_reference", True, reverse_verification)
    add_check(checks, "reverse_order_byte_identical", identical,
              f"strains_tsv={sha256_file(medium_out / 'strains.tsv')} "
              f"jsonl={sha256_file(medium_out / 'strains.jsonl')}")

    split_base = WORK / "corpus" / "medium-split"
    reset_dir(split_base)
    run([sys.executable, ROOT / "tools" / "split_corpus.py",
         "--corpus", medium_dir, "--out-base", split_base, "--parts", "3"])
    split_results: list[Path] = []
    for index in range(3):
        split_dir = split_base / f"part-{index:02d}"
        split_out = WORK / "results" / f"medium-split-{index}"
        screen(split_dir, split_out)
        split_results.append(split_out)
    split_verification = verify(split_results, medium_dir / "reference.tsv")
    add_check(checks, "split_submission_reference", True, split_verification)

    full_json = {
        json.loads(line)["strain_id"]: json.loads(line)
        for line in (medium_out / "strains.jsonl").read_text(encoding="utf-8").splitlines()
        if line
    }
    split_json: dict[str, dict] = {}
    for directory in split_results:
        for line in (directory / "strains.jsonl").read_text(encoding="utf-8").splitlines():
            if line:
                record = json.loads(line)
                split_json[record["strain_id"]] = record
    add_check(checks, "split_per_strain_content", full_json == split_json,
              f"strains={len(full_json)}")

    medium_summary = json.loads((medium_out / "summary.json").read_text(encoding="utf-8"))
    add_check(checks, "condition_versions_present",
              len(medium_summary["used_conditions"]) == 2
              and all(item["condition_version"] and item["target_version"]
                      for item in medium_summary["used_conditions"]),
              json.dumps(medium_summary["used_conditions"], ensure_ascii=False))

    result["ok"] = all(item["ok"] for item in checks)
    result["generated_at"] = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    result["machine"] = {
        "platform": sys.platform,
        "cpu_count": os.cpu_count(),
    }
    serialized = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
    (WORK / "acceptance-result.json").write_text(serialized, encoding="utf-8")
    print(serialized, end="")
    if not result["ok"]:
        return 1
    print("ACCEPTANCE_OK")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except Exception as error:
        print(f"ACCEPTANCE_FAILED {error}", file=sys.stderr)
        raise SystemExit(1)

