#!/usr/bin/env python3
"""End-to-end acceptance for RailReveal/1.

Runs the C++ kernel under the four required byte-arrival shapes for every
generated profile, compares its JSONL outputs with the independent Python
checklist, checks cross-shape determinism and replacement characters, and
evaluates the performance clauses from the task.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import time
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "build" / "rail_rectify"
CORPUS_ROOT = ROOT / "work" / "corpus"
RUN_ROOT = ROOT / "work" / "acceptance" / "runs"
REPORT_PATH = ROOT / "work" / "acceptance" / "report.json"

REQUIRED_MODES: List[Tuple[str, str]] = [
    ("byte", "byte"),
    ("bytes16", "bytes:16"),
    ("chunk4096", "chunk:4096"),
    ("burst256k", "burst:256k"),
]
EXTRA_FUNCTIONAL_MODES: List[Tuple[str, str]] = [
    ("bytes3", "bytes:3"),
    ("bytes13", "bytes:13"),
    ("bytes97", "bytes:97"),
    ("chunk1k", "chunk:1"),
]
JSONL_FILES = ["ledger.jsonl", "dispatch.jsonl", "findings.jsonl"]
EXPECTED_FILES = {
    "ledger.jsonl": "ledger.expected.jsonl",
    "dispatch.jsonl": "dispatch.expected.jsonl",
    "findings.jsonl": "findings.expected.jsonl",
}
REPLACEMENT_BYTES = b"\xef\xbf\xbd"
MIB = 1024 * 1024


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_jsonl(path: Path) -> List[Dict[str, Any]]:
    rows: List[Dict[str, Any]] = []
    with path.open("r", encoding="utf-8") as handle:
        for line_number, line in enumerate(handle, 1):
            if not line.strip():
                continue
            try:
                rows.append(json.loads(line))
            except json.JSONDecodeError as exc:
                raise AssertionError(f"{path}:{line_number}: invalid JSON: {exc}") from exc
    return rows


def normalize_for_compare(value: Any) -> Any:
    """Remove generator-only fields and prose messages not part of the contract."""
    if isinstance(value, dict):
        return {
            key: normalize_for_compare(item)
            for key, item in value.items()
            if not key.startswith("_") and key != "message"
        }
    if isinstance(value, list):
        return [normalize_for_compare(item) for item in value]
    return value


def deep_diff(actual: Any, expected: Any, path: str = "$", limit: int = 30) -> List[str]:
    errors: List[str] = []
    if isinstance(expected, dict) and isinstance(actual, dict):
        for key in expected:
            if key not in actual:
                errors.append(f"{path}.{key}: missing actual key")
            else:
                errors.extend(deep_diff(actual[key], expected[key], f"{path}.{key}", limit))
            if len(errors) >= limit:
                return errors
        for key in actual:
            if key not in expected:
                errors.append(f"{path}.{key}: unexpected actual key")
        return errors
    if isinstance(expected, list) and isinstance(actual, list):
        if len(actual) != len(expected):
            errors.append(f"{path}: list length actual={len(actual)} expected={len(expected)}")
            return errors
        for index, (actual_item, expected_item) in enumerate(zip(actual, expected)):
            errors.extend(deep_diff(actual_item, expected_item, f"{path}[{index}]", limit))
            if len(errors) >= limit:
                return errors
        return errors
    if actual != expected:
        errors.append(f"{path}: actual={actual!r} expected={expected!r}")
    return errors


def compare_jsonl(actual_path: Path, expected_path: Path, label: str) -> List[str]:
    if not actual_path.exists():
        return [f"{label}: missing output {actual_path}"]
    actual_rows = load_jsonl(actual_path)
    expected_rows = load_jsonl(expected_path)
    if len(actual_rows) != len(expected_rows):
        return [f"{label}: row count actual={len(actual_rows)} expected={len(expected_rows)}"]
    errors: List[str] = []
    for index, (actual, expected) in enumerate(zip(actual_rows, expected_rows)):
        diffs = deep_diff(normalize_for_compare(actual),
                          normalize_for_compare(expected), f"{label}[{index}]")
        if diffs:
            errors.extend(diffs[:10])
            if len(errors) >= 30:
                break
    return errors


def scan_replacement_chars(paths: List[Path]) -> List[str]:
    errors: List[str] = []
    for path in paths:
        if path.is_file() and REPLACEMENT_BYTES in path.read_bytes():
            errors.append(f"U+FFFD byte sequence found in {path}")
    return errors


def run_mode(profile_dir: Path, profile: str, mode_name: str, mode_spec: str,
             timeout_seconds: int) -> Dict[str, Any]:
    run_dir = RUN_ROOT / profile / mode_name
    run_dir.mkdir(parents=True, exist_ok=True)
    stream = profile_dir / "stream.reveal"
    command = [str(BIN), str(stream), str(run_dir), mode_spec]
    started = time.monotonic()
    completed = subprocess.run(command, cwd=str(ROOT), capture_output=True,
                               text=True, timeout=timeout_seconds)
    wall_seconds = time.monotonic() - started
    result: Dict[str, Any] = {
        "profile": profile,
        "mode_name": mode_name,
        "mode_spec": mode_spec,
        "run_dir": str(run_dir.relative_to(ROOT)),
        "returncode": completed.returncode,
        "stdout": completed.stdout.strip(),
        "stderr": completed.stderr.strip(),
        "wall_seconds": round(wall_seconds, 6),
        "correctness_errors": [],
        "hash": {},
        "summary": None,
        "performance": {},
    }
    if completed.returncode != 0:
        result["correctness_errors"].append(
            f"process failed rc={completed.returncode}: {completed.stderr[-1000:]}")
        return result

    summary_path = run_dir / "summary.json"
    if summary_path.exists():
        summary = json.loads(summary_path.read_text(encoding="utf-8"))
        result["summary"] = summary
        result["performance"] = summary.get("metrics", {})

    for filename in JSONL_FILES:
        expected_name = EXPECTED_FILES[filename]
        errors = compare_jsonl(run_dir / filename, profile_dir / expected_name,
                               f"{profile}/{mode_name}/{filename}")
        result["correctness_errors"].extend(errors)
        result["hash"][filename] = sha256_file(run_dir / filename)
    result["replacement_errors"] = scan_replacement_chars(
        [run_dir / name for name in JSONL_FILES] + [run_dir / "dispatch.txt",
                                                     run_dir / "manual-review.txt"])
    result["correctness_errors"].extend(result["replacement_errors"])
    return result


def evaluate_performance(profile: str, mode_name: str, result: Dict[str, Any],
                         manifest: Dict[str, Any]) -> List[str]:
    errors: List[str] = []
    metrics = result.get("performance") or {}
    if not metrics:
        return [f"{profile}/{mode_name}: missing metrics"]
    throughput = float(metrics.get("throughput_mib_per_s", 0.0))
    rss_kib = int(metrics.get("peak_rss_kib", 0))
    p99_ns = int(metrics.get("latency_p99_ns", 0))

    # Clause 7 low-memory combination is the conservative all-mode gate selected
    # for both scale profiles in this implementation. Requirement 8 extends the
    # selected promise to every arrival shape and both scale boundaries.
    if profile in ("min", "max"):
        min_throughput = 26.0
        max_rss_kib = 160 * 1024
        max_p99_ns = 40_000_000
        if throughput < min_throughput:
            errors.append(f"{profile}/{mode_name}: throughput {throughput:.3f} < {min_throughput:g} MiB/s")
        if rss_kib > max_rss_kib:
            errors.append(f"{profile}/{mode_name}: RSS {rss_kib} KiB > {max_rss_kib} KiB")
        if p99_ns > max_p99_ns:
            errors.append(f"{profile}/{mode_name}: P99 {p99_ns} ns > {max_p99_ns} ns")

    combos = {
        "clause6_strict": {
            "throughput_mib_s": throughput,
            "throughput_min": 55.0,
            "rss_kib": rss_kib,
            "rss_max_kib": 384 * 1024,
            "p99_ns": p99_ns,
            "p99_max_ns": 18_000_000,
            "pass": throughput >= 55.0 and rss_kib <= 384 * 1024 and p99_ns <= 18_000_000,
        },
        "clause7_low_memory": {
            "throughput_mib_s": throughput,
            "throughput_min": 26.0,
            "rss_kib": rss_kib,
            "rss_max_kib": 160 * 1024,
            "p99_ns": p99_ns,
            "p99_max_ns": 40_000_000,
            "pass": throughput >= 26.0 and rss_kib <= 160 * 1024 and p99_ns <= 40_000_000,
        },
        "clause7_high_throughput": {
            "throughput_mib_s": throughput,
            "throughput_min": 100.0,
            "rss_kib": rss_kib,
            "rss_max_kib": 512 * 1024,
            "p99_ns": p99_ns,
            "p99_max_ns": 9_000_000,
            "pass": throughput >= 100.0 and rss_kib <= 512 * 1024 and p99_ns <= 9_000_000,
        },
    }
    result["performance_combos"] = combos

    # The final acceptance clause is an OR between clause 6 and either clause 7
    # combination. The low-memory gate above already covers requirement 8.
    if profile == "max" and mode_name == "burst256k":
        if not any(combo["pass"] for combo in combos.values()):
            errors.append("max/burst256k: none of clause6/clause7 performance combinations passed")
    return errors


def print_table(results: List[Dict[str, Any]]) -> None:
    print("\n=== RailReveal acceptance ===")
    header = f"{'profile':<10} {'mode':<12} {'rc':>2} {'MiB/s':>9} {'RSS KiB':>10} {'P99 ms':>9} {'errs':>5}"
    print(header)
    print("-" * len(header))
    for result in results:
        metrics = result.get("performance") or {}
        p99_ms = int(metrics.get("latency_p99_ns", 0)) / 1_000_000.0
        print(f"{result['profile']:<10} {result['mode_name']:<12} "
              f"{result['returncode']:>2} {float(metrics.get('throughput_mib_per_s', 0)):>9.3f} "
              f"{int(metrics.get('peak_rss_kib', 0)):>10d} {p99_ms:>9.3f} "
              f"{len(result['correctness_errors']):>5d}")
    print()


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profiles", default="functional,min,max")
    parser.add_argument("--timeout", type=int, default=180)
    parser.add_argument("--skip-extra", action="store_true",
                        help="skip extra arbitrary-cut functional modes")
    args = parser.parse_args(argv)

    if not BIN.exists():
        print(f"ERROR: {BIN} does not exist. Run tools/run_acceptance.sh or build first.",
              file=sys.stderr)
        return 2

    profiles = [name.strip() for name in args.profiles.split(",") if name.strip()]
    RUN_ROOT.mkdir(parents=True, exist_ok=True)
    all_results: List[Dict[str, Any]] = []
    all_errors: List[str] = []

    for profile in profiles:
        profile_dir = CORPUS_ROOT / profile
        manifest_path = profile_dir / "manifest.json"
        if not manifest_path.exists():
            all_errors.append(f"missing {manifest_path}; run tools/generate_corpus.py")
            continue
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        stream = profile_dir / "stream.reveal"
        all_errors.extend(scan_replacement_chars([stream]))

        modes = list(REQUIRED_MODES)
        if profile == "functional" and not args.skip_extra:
            modes.extend(EXTRA_FUNCTIONAL_MODES)

        profile_results: List[Dict[str, Any]] = []
        for mode_name, mode_spec in modes:
            print(f"Running {profile}/{mode_name} ({mode_spec}) ...", flush=True)
            result = run_mode(profile_dir, profile, mode_name, mode_spec, args.timeout)
            all_results.append(result)
            profile_results.append(result)
            all_errors.extend(f"{profile}/{mode_name}: {error}"
                              for error in result["correctness_errors"])
            all_errors.extend(evaluate_performance(profile, mode_name, result, manifest))

        required = [r for r in profile_results if r["mode_name"] in dict(REQUIRED_MODES)]
        if len(required) == len(REQUIRED_MODES) and all(r["returncode"] == 0 for r in required):
            for filename in JSONL_FILES:
                hashes = {r["mode_name"]: r["hash"].get(filename) for r in required}
                unique = set(hashes.values())
                if len(unique) != 1 or None in unique:
                    all_errors.append(
                        f"{profile}: {filename} differs across required modes: {hashes}")

    report = {
        "generated_at_unix": time.time(),
        "root": str(ROOT),
        "binary": str(BIN),
        "profiles": profiles,
        "result_count": len(all_results),
        "error_count": len(all_errors),
        "errors": all_errors,
        "results": all_results,
    }
    REPORT_PATH.parent.mkdir(parents=True, exist_ok=True)
    REPORT_PATH.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n",
                           encoding="utf-8")
    print_table(all_results)
    print(f"Report: {REPORT_PATH.relative_to(ROOT)}")
    if all_errors:
        print(f"\nACCEPTANCE FAILED with {len(all_errors)} error(s):", file=sys.stderr)
        for error in all_errors[:80]:
            print(f" - {error}", file=sys.stderr)
        return 1
    print("\nACCEPTANCE PASSED: zero checklist differences, deterministic modes, "
          "no U+FFFD, and performance gates satisfied.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
