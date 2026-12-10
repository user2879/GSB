#!/usr/bin/env python3
"""End-to-end acceptance checks for correctness, boundaries, order, time and RSS."""

from __future__ import annotations

import argparse
import json
import random
import shutil
import subprocess
import sys
import tempfile
import time
from collections import Counter
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def find_executable(explicit: str | None, names: list[str]) -> Path:
    if explicit:
        path = Path(explicit)
        if path.is_file():
            return path
        raise SystemExit(f"executable not found: {path}")
    for directory in ("build", "build-local", "build-release", "."):
        for name in names:
            candidate = ROOT / directory / name
            if candidate.is_file():
                return candidate
    raise SystemExit("build the project first (cmake --build build)")


def run(command: list[str], *, timeout: float) -> float:
    started = time.perf_counter()
    subprocess.run(command, check=True, timeout=timeout, stdout=subprocess.DEVNULL,
                   stderr=subprocess.PIPE)
    return (time.perf_counter() - started) * 1000.0


def generate(directory: Path, indices: int, length: int, seed: int) -> Path:
    subprocess.run(
        [sys.executable, str(ROOT / "tools" / "generate_corpus.py"),
         "--output", str(directory), "--indices", str(indices),
         "--candidates", "400", "--length", str(length), "--seed", str(seed)],
        check=True,
    )
    return directory / "corpus.jsonl"


def make_reference(reference_writer: Path, corpus: Path, top_k: int) -> Path:
    reference = corpus.parent / "reference.jsonl"
    subprocess.run(
        [str(reference_writer), str(corpus), str(reference), "--top-k", str(top_k)],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
    )
    return reference


def run_filter(binary: Path, corpus: Path, reference: Path, top_k: int,
               output: Path) -> tuple[float, dict]:
    wall_ms = run(
        [str(binary), "--input", str(corpus), "--reference", str(reference),
         "--output", str(output), "--top-k", str(top_k), "--threads", "8", "--quiet"],
        timeout=60.0,
    )
    return wall_ms, json.loads(output.read_text(encoding="utf-8"))


def validate_result(result: dict, expected_total: int, top_k: int) -> None:
    summary = result["summary"]
    indices = result["indices"]
    assert len(indices) == expected_total
    assert summary["total_indices"] == expected_total
    assert summary["usable_indices"] + summary["review_indices"] + \
        summary["undeterminable_indices"] == expected_total
    assert summary["counts_consistent"] is True

    by_id = {item["index_id"]: item for item in indices}
    assert len(by_id) == expected_total

    for item in indices:
        assert item["decision"] in {"usable", "review", "undeterminable"}
        candidates = item["candidates"]
        assert len(candidates) <= top_k
        for left, right in zip(candidates, candidates[1:]):
            assert (left["score"], left["reflection_id"]) <= \
                (right["score"], right["reflection_id"])
        ref = item["reference"]
        assert ref["status"] in {"match", "mismatch", "absent", "not_checked"}
        if item["decision"] != "undeterminable":
            assert ref["status"] == "match", (item["index_id"], ref)
            assert ref["max_abs_score_error"] <= 1e-6

    statuses = Counter(item["status"] for item in indices)
    assert statuses["boundary_all_zero"] >= 1
    assert statuses["boundary_repeated_intensity"] >= 1
    assert statuses["boundary_single_nonzero"] >= 1
    assert statuses["invalid_length"] >= 1
    assert statuses["non_finite_intensity"] >= 1
    assert statuses["missing_geometry"] >= 1


def validate_order_independence(base: dict, shuffled: dict) -> None:
    base_by_id = {item["index_id"]: item for item in base["indices"]}
    shuffled_by_id = {item["index_id"]: item for item in shuffled["indices"]}
    assert base_by_id.keys() == shuffled_by_id.keys()
    for index_id, left in base_by_id.items():
        right = shuffled_by_id[index_id]
        assert left["status"] == right["status"]
        assert left["decision"] == right["decision"]
        assert [item["reflection_id"] for item in left["candidates"]] == \
            [item["reflection_id"] for item in right["candidates"]]
        for a, b in zip(left["candidates"], right["candidates"]):
            assert abs(a["score"] - b["score"]) <= 1e-9


def check_tier(name: str, binary: Path, reference_writer: Path, directory: Path,
               indices: int, length: int, seed: int, time_limit_ms: float,
               memory_limit_mib: float, top_k: int) -> dict:
    corpus = generate(directory, indices, length, seed)
    reference = make_reference(reference_writer, corpus, top_k)
    output = directory / "result.json"
    wall_ms, result = run_filter(binary, corpus, reference, top_k, output)
    validate_result(result, indices, top_k)
    summary = result["summary"]
    assert summary["elapsed_ms"] <= time_limit_ms, (name, summary["elapsed_ms"])
    assert wall_ms <= time_limit_ms, (name, wall_ms)
    assert summary["peak_rss_mib"] <= memory_limit_mib, (name, summary["peak_rss_mib"])
    return result


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary")
    parser.add_argument("--reference-writer")
    parser.add_argument("--keep", action="store_true", help="Keep generated corpora")
    parser.add_argument("--skip-large", action="store_true")
    parser.add_argument("--top-k", type=int, default=12)
    args = parser.parse_args()

    binary = find_executable(args.binary, ["diffraction_filter"])
    reference_writer = find_executable(args.reference_writer, ["diffraction_reference"])
    work = Path(tempfile.mkdtemp(prefix="diffraction-acceptance-"))
    try:
        small_result = check_tier(
            "small-120x512", binary, reference_writer, work / "small",
            indices=120, length=512, seed=101, time_limit_ms=300.0,
            memory_limit_mib=128.0, top_k=args.top_k,
        )
        print("small-120x512: PASS")

        small_corpus = work / "small" / "corpus.jsonl"
        shuffled = work / "small" / "corpus-shuffled.jsonl"
        lines = small_corpus.read_text(encoding="utf-8").splitlines(keepends=True)
        random.Random(991).shuffle(lines)
        shuffled.write_text("".join(lines), encoding="utf-8")
        shuffled_output = work / "small" / "result-shuffled.json"
        _, shuffled_result = run_filter(
            binary, shuffled, work / "small" / "reference.jsonl", args.top_k,
            shuffled_output,
        )
        validate_order_independence(small_result, shuffled_result)
        print("order-independence: PASS")

        if not args.skip_large:
            normal_result = check_tier(
                "normal-800x512", binary, reference_writer, work / "normal",
                indices=800, length=512, seed=202, time_limit_ms=1500.0,
                memory_limit_mib=128.0, top_k=args.top_k,
            )
            print("normal-800x512: PASS")

            long_result = check_tier(
                "long-800x2048", binary, reference_writer, work / "long",
                indices=800, length=2048, seed=303, time_limit_ms=3000.0,
                memory_limit_mib=160.0, top_k=args.top_k,
            )
            print("long-800x2048: PASS")

            for label, result in (("normal", normal_result), ("long", long_result)):
                summary = result["summary"]
                print(f"{label}: elapsed={summary['elapsed_ms']:.3f} ms "
                      f"peak_rss={summary['peak_rss_mib']:.3f} MiB "
                      f"matched={summary['reference_matched']} "
                      f"mismatched={summary['reference_mismatched']}")

        print("all acceptance checks passed")
    finally:
        if args.keep:
            print(f"kept corpora in {work}")
        else:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
