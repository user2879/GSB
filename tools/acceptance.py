#!/usr/bin/env python3
"""End-to-end acceptance for the GSB stroke preview kernel."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

VALID_STATES = {
    "COMPLETE",
    "INCOMPLETE",
    "TRUNCATED",
    "MISSING_METADATA",
    "EMPTY_OPERATION",
    "SINGLE_POINT_SUBPATH",
    "DECLARED_POINT_MISMATCH",
    "INVALID_PATH",
    "DUPLICATE_CONFLICT",
}
VALID_CONCLUSIONS = {"PRESENTABLE", "NEEDS_REVIEW", "RETURN_TO_STATION"}
HARD_INCOMPLETE = {"INCOMPLETE", "TRUNCATED", "MISSING_METADATA", "DUPLICATE_CONFLICT"}


class AcceptanceError(RuntimeError):
    pass


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def run(command: list[str], cwd: Path, timeout: float = 240.0) -> subprocess.CompletedProcess[str]:
    started = time.monotonic()
    completed = subprocess.run(
        command,
        cwd=cwd,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
        check=False,
    )
    elapsed = time.monotonic() - started
    if completed.returncode != 0:
        raise AcceptanceError(
            f"command failed ({completed.returncode}) after {elapsed:.3f}s: "
            + " ".join(command)
            + f"\nstdout:\n{completed.stdout}\nstderr:\n{completed.stderr}"
        )
    return completed


def load_jsonl(path: Path) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    with path.open("r", encoding="utf-8") as handle:
        for line_number, line in enumerate(handle, 1):
            if not line.strip():
                continue
            try:
                value = json.loads(line)
            except json.JSONDecodeError as error:
                raise AcceptanceError(f"{path}:{line_number}: {error}") from error
            if not isinstance(value, dict):
                raise AcceptanceError(f"{path}:{line_number}: row is not an object")
            rows.append(value)
    return rows


def load_json(path: Path) -> dict[str, Any]:
    with path.open("r", encoding="utf-8") as handle:
        value = json.load(handle)
    if not isinstance(value, dict):
        raise AcceptanceError(f"{path}: expected JSON object")
    return value


def generate(root: Path, executable: Path, profile: str, out_dir: Path) -> dict[str, Any]:
    run([str(executable), "generate", "--profile", profile, "--out-dir", str(out_dir)], root)
    return load_json(out_dir / "manifest.json")


def execute(root: Path, executable: Path, corpus: Path, out_dir: Path, chunk: int) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    run(
        [
            str(executable),
            "run",
            "--stream",
            str(corpus / "stream.gsbv"),
            "--reference",
            str(corpus / "reference.jsonl"),
            "--allowlist",
            str(corpus / "allowlist.jsonl"),
            "--out",
            str(out_dir),
            "--io-chunk",
            str(chunk),
        ],
        root,
    )
    summary = load_json(out_dir / "summary.json")
    records = load_jsonl(out_dir / "records.jsonl")
    return summary, records


def check_records(corpus: Path, records: list[dict[str, Any]]) -> dict[str, int]:
    references = {row["record_id"]: row for row in load_jsonl(corpus / "reference.jsonl")}
    allowlist: set[int] = set()
    for row in load_jsonl(corpus / "allowlist.jsonl"):
        if row.get("presentable", True):
            allowlist.add(int(row["record_id"]))

    ids = [int(row["record_id"]) for row in records]
    if ids != sorted(ids) or len(ids) != len(set(ids)):
        raise AcceptanceError("records are not uniquely sorted by record_id")

    status_mismatches = 0
    allowlist_disagreements = 0
    missing_review_deltas = 0
    incomplete_with_geometry = 0
    for row in records:
        record_id = int(row["record_id"])
        state = row.get("state")
        conclusion = row.get("conclusion")
        if state not in VALID_STATES:
            raise AcceptanceError(f"record {record_id}: invalid state {state!r}")
        if conclusion not in VALID_CONCLUSIONS:
            raise AcceptanceError(f"record {record_id}: invalid conclusion {conclusion!r}")
        if not isinstance(row.get("reason"), str) or not row["reason"]:
            raise AcceptanceError(f"record {record_id}: missing reason category")
        reference = references.get(record_id)
        if reference is not None and reference.get("status") is not None:
            if state != reference["status"]:
                status_mismatches += 1
        if record_id in allowlist and conclusion != "PRESENTABLE":
            allowlist_disagreements += 1
        if conclusion == "NEEDS_REVIEW":
            if "pixel_delta" not in row or "bbox_delta" not in row:
                missing_review_deltas += 1
            bbox_delta = row.get("bbox_delta")
            if not isinstance(bbox_delta, dict) or not all(
                key in bbox_delta for key in ("left", "top", "right", "bottom")
            ):
                missing_review_deltas += 1
        if state in HARD_INCOMPLETE and row.get("mask") is not None:
            incomplete_with_geometry += 1
        if state == "COMPLETE" and not row.get("complete"):
            raise AcceptanceError(f"record {record_id}: COMPLETE but complete=false")

    if status_mismatches:
        raise AcceptanceError(f"{status_mismatches} reference status mismatches")
    if allowlist_disagreements:
        raise AcceptanceError(f"{allowlist_disagreements} allowlist disagreements")
    if missing_review_deltas:
        raise AcceptanceError(f"{missing_review_deltas} NEEDS_REVIEW rows lack deviation fields")
    if incomplete_with_geometry:
        raise AcceptanceError(f"{incomplete_with_geometry} incomplete rows exposed geometry")

    return {
        "records": len(records),
        "status_mismatches": status_mismatches,
        "allowlist_disagreements": allowlist_disagreements,
        "incomplete_with_geometry": incomplete_with_geometry,
    }


def check_smoke_states(records: list[dict[str, Any]]) -> None:
    by_id = {int(row["record_id"]): row for row in records}
    expected = {
        1: "EMPTY_OPERATION",
        2: "SINGLE_POINT_SUBPATH",
        3: "DECLARED_POINT_MISMATCH",
        4: "COMPLETE",
        10: "INCOMPLETE",
        11: "MISSING_METADATA",
        12: "INCOMPLETE",
    }
    for record_id, state in expected.items():
        if by_id.get(record_id, {}).get("state") != state:
            raise AcceptanceError(
                f"smoke record {record_id}: expected {state}, got {by_id.get(record_id)}"
            )
    if by_id[4].get("implicit_commands", 0) <= 0:
        raise AcceptanceError("smoke implicit-command record was not recognized")
    if by_id[12].get("mask") is not None:
        raise AcceptanceError("truncated smoke record exposed partial geometry")
    if not by_id[12].get("truncated"):
        raise AcceptanceError("smoke truncated record was not explicitly marked")


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AcceptanceError(message)


def profile_check(
    name: str,
    manifest: dict[str, Any],
    summary: dict[str, Any],
    *,
    min_bytes: int,
    max_bytes: int,
    min_records: int,
    max_records: int,
    max_ms: float,
    max_rss_kib: int,
) -> dict[str, Any]:
    size = int(manifest["stream_bytes"])
    records = int(summary["records"])
    require(min_bytes <= size <= max_bytes, f"{name}: stream size {size} outside [{min_bytes},{max_bytes}]")
    require(min_records <= records <= max_records, f"{name}: record count {records} outside band")
    require(float(summary["elapsed_ms"]) <= max_ms, f"{name}: elapsed {summary['elapsed_ms']} > {max_ms} ms")
    require(int(summary["peak_rss_kib"]) <= max_rss_kib, f"{name}: RSS {summary['peak_rss_kib']} > {max_rss_kib} KiB")
    require(
        float(summary["reproduction_match_ratio"]) >= 0.99,
        f"{name}: reproduction ratio below 99%",
    )
    require(int(summary["allowlist_disagreements"]) == 0, f"{name}: allowlist disagreement")
    require(int(summary["status_mismatches"]) == 0, f"{name}: status mismatch")
    return {
        "profile": name,
        "stream_bytes": size,
        "records": records,
        "elapsed_ms": summary["elapsed_ms"],
        "peak_rss_kib": summary["peak_rss_kib"],
        "reproduction_match_ratio": summary["reproduction_match_ratio"],
        "presentable": summary["presentable"],
        "needs_review": summary["needs_review"],
        "return_to_station": summary["return_to_station"],
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--quick", action="store_true", help="skip 2400-record max profile")
    parser.add_argument("--out", type=Path, default=None)
    args = parser.parse_args()

    root = args.root.resolve()
    executable = root / "build" / "gsb"
    report: dict[str, Any] = {"root": str(root), "checks": [], "profiles": {}}

    if not args.skip_build:
        run(["cmake", "-S", ".", "-B", "build", "-DCMAKE_BUILD_TYPE=Release", "-DGSB_BUILD_TESTS=ON"], root)
        run(["cmake", "--build", "build", "-j", str(max(1, os.cpu_count() or 1))], root)
        run(["ctest", "--test-dir", "build", "--output-on-failure"], root)
        report["checks"].append({"name": "build-and-google-tests", "ok": True})
    require(executable.exists(), "build/gsb does not exist; run without --skip-build first")

    with tempfile.TemporaryDirectory(prefix="gsb-acceptance-") as temporary:
        temp = Path(temporary)
        smoke_dir = temp / "smoke"
        smoke_manifest = generate(root, executable, "smoke", smoke_dir)
        if int(smoke_manifest["truncated_frames"]) < 1:
            raise AcceptanceError("smoke profile did not contain a truncated frame")

        smoke_hashes: dict[str, str] = {}
        smoke_records: list[dict[str, Any]] = []
        for chunk in (1, 7, 64, 4096, 262144):
            out = temp / f"smoke-out-{chunk}"
            summary, records = execute(root, executable, smoke_dir, out, chunk)
            check_records(smoke_dir, records)
            smoke_hashes[str(chunk)] = sha256(out / "records.jsonl")
            smoke_records = records
            report["profiles"].setdefault("smoke", []).append(
                {"chunk": chunk, "elapsed_ms": summary["elapsed_ms"], "peak_rss_kib": summary["peak_rss_kib"]}
            )
        require(len(set(smoke_hashes.values())) == 1, "smoke records differ by read chunk shape")
        check_smoke_states(smoke_records)

        stream_bytes = (smoke_dir / "stream.gsbv").read_bytes()
        split_at = 41
        segment_a = temp / "segment-a.bin"
        segment_b = temp / "segment-b.bin"
        segment_a.write_bytes(stream_bytes[:split_at])
        segment_b.write_bytes(stream_bytes[split_at:])
        split_out = temp / "smoke-split-out"
        run(
            [
                str(executable),
                "run",
                "--stream",
                f"{segment_a},{segment_b}",
                "--reference",
                str(smoke_dir / "reference.jsonl"),
                "--allowlist",
                str(smoke_dir / "allowlist.jsonl"),
                "--out",
                str(split_out),
                "--io-chunk",
                "3",
            ],
            root,
        )
        split_records = load_jsonl(split_out / "records.jsonl")
        check_records(smoke_dir, split_records)
        require(
            sha256(split_out / "records.jsonl") == next(iter(smoke_hashes.values())),
            "physical two-segment split changed record conclusions",
        )
        report["checks"].append({"name": "chunk-shape-invariance", "ok": True, "sha256": next(iter(smoke_hashes.values()))})
        report["checks"].append({"name": "physical-two-segment-cut", "ok": True, "split_at": split_at})
        report["checks"].append({"name": "smoke-special-states-and-truncation", "ok": True})

        profiles = ["small", "mid", "mixed"]
        if not args.quick:
            profiles.append("max")
        for profile in profiles:
            corpus = temp / profile
            manifest = generate(root, executable, profile, corpus)
            shape_hashes: set[str] = set()
            chosen_summary: dict[str, Any] | None = None
            chosen_records: list[dict[str, Any]] = []
            for chunk in (32768, 262144):
                out = temp / f"{profile}-out-{chunk}"
                summary, records = execute(root, executable, corpus, out, chunk)
                check_records(corpus, records)
                shape_hashes.add(sha256(out / "records.jsonl"))
                chosen_summary = summary
                chosen_records = records
            require(len(shape_hashes) == 1, f"{profile}: records differ by read chunk shape")
            assert chosen_summary is not None
            if profile == "small":
                measurement = profile_check(
                    profile,
                    manifest,
                    chosen_summary,
                    min_bytes=6 * 1024 * 1024,
                    max_bytes=40 * 1024 * 1024,
                    min_records=400,
                    max_records=1400,
                    max_ms=9000,
                    max_rss_kib=320 * 1024,
                )
            elif profile == "mid":
                measurement = profile_check(
                    profile,
                    manifest,
                    chosen_summary,
                    min_bytes=6 * 1024 * 1024,
                    max_bytes=40 * 1024 * 1024,
                    min_records=400,
                    max_records=1400,
                    max_ms=9000,
                    max_rss_kib=320 * 1024,
                )
            elif profile == "max":
                measurement = profile_check(
                    profile,
                    manifest,
                    chosen_summary,
                    min_bytes=6 * 1024 * 1024,
                    max_bytes=40 * 1024 * 1024,
                    min_records=1400,
                    max_records=2400,
                    max_ms=18000,
                    max_rss_kib=480 * 1024,
                )
            else:
                measurement = profile_check(
                    profile,
                    manifest,
                    chosen_summary,
                    min_bytes=6 * 1024 * 1024,
                    max_bytes=40 * 1024 * 1024,
                    min_records=400,
                    max_records=2400,
                    max_ms=14000,
                    max_rss_kib=480 * 1024,
                )
                elapsed = float(chosen_summary["elapsed_ms"])
                rss = int(chosen_summary["peak_rss_kib"])
                require(elapsed <= 9000 and rss <= 320 * 1024, "mixed: 9s/320MiB combination failed")
                require(elapsed <= 14000 and rss <= 220 * 1024, "mixed: 14s/220MiB combination failed")
                require(elapsed <= 6000 and rss <= 480 * 1024, "mixed: 6s/480MiB combination failed")
                require(
                    float(chosen_summary["reproduction_match_ratio"]) >= 0.99,
                    "mixed: reproduction ratio below 99%",
                )
                require(any(row["conclusion"] == "NEEDS_REVIEW" for row in chosen_records),
                        "mixed: no NEEDS_REVIEW sample was exercised")
                report["checks"].append({"name": "mixed-three-resource-combinations", "ok": True})
            measurement["chunk_shapes_identical"] = True
            report["profiles"][profile] = measurement

    output = args.out if args.out is not None else root / "artifacts" / "acceptance.json"
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("w", encoding="utf-8") as handle:
        json.dump(report, handle, ensure_ascii=False, indent=2)
        handle.write("\n")
    print(json.dumps({"ok": True, "report": str(output)}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AcceptanceError as error:
        print(f"acceptance failed: {error}", file=sys.stderr)
        raise SystemExit(1)
