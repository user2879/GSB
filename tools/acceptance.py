#!/usr/bin/env python3
"""Fast end-to-end acceptance for dispatch kernel correctness and stability."""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def run(command: list[str], *, capture: bool = True) -> subprocess.CompletedProcess[str]:
    process = subprocess.run(
        command,
        text=True,
        stdout=subprocess.PIPE if capture else None,
        stderr=subprocess.PIPE if capture else None,
        check=False,
    )
    if process.returncode != 0:
        stderr = process.stderr.strip() if process.stderr else ""
        raise RuntimeError(f"command failed ({process.returncode}): {' '.join(command)}\n{stderr}")
    return process


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def split_file(path: Path, directory: Path, parts: int) -> list[tuple[Path, int]]:
    data = path.read_bytes()
    cuts = [0]
    for part in range(1, parts):
        cuts.append(max(cuts[-1] + 1, len(data) * part // parts + part * 3))
    cuts.append(len(data))
    result: list[tuple[Path, int]] = []
    directory.mkdir(parents=True, exist_ok=True)
    for index in range(parts):
        chunk = directory / f"chunk-{index}.bin"
        chunk.write_bytes(data[cuts[index] : cuts[index + 1]])
        result.append((chunk, cuts[index]))
    return result


def compare_snapshot(left: Path, right: Path) -> dict[str, bool]:
    names = ("results.tsv", "channels.tsv", "aborts.tsv", "summary.json", "tag_index.meta")
    comparisons = {name: sha256(left / name) == sha256(right / name) for name in names}
    return comparisons


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--gsbk", type=Path, default=Path("build/gsbk"))
    parser.add_argument("--python", default=sys.executable)
    parser.add_argument("--instructions", type=int, default=50_000)
    parser.add_argument("--channels", type=int, default=16)
    parser.add_argument("--work-dir", type=Path)
    parser.add_argument("--report", type=Path, default=Path("artifacts/acceptance-report.json"))
    args = parser.parse_args()

    root = Path(__file__).resolve().parent.parent
    gsbk = (root / args.gsbk).resolve() if not args.gsbk.is_absolute() else args.gsbk
    if not gsbk.exists():
        raise SystemExit(f"gsbk not found: {gsbk}")
    temporary = None
    if args.work_dir is None:
        temporary = tempfile.TemporaryDirectory(prefix="gsb-acceptance-")
        work = Path(temporary.name)
    else:
        work = args.work_dir.resolve()
        work.mkdir(parents=True, exist_ok=True)

    batch = work / "batch.tsv"
    notices = work / "notices.tsv"
    run(
        [
            args.python,
            str(root / "tools/generate_batch.py"),
            "--instructions",
            str(args.instructions),
            "--channels",
            str(args.channels),
            "--out",
            str(batch),
            "--notices",
            str(notices),
            "--notice-count",
            "6",
        ]
    )
    # Preserve a full-range unsigned tag to exercise exact lookup beyond the
    # dense registration range, plus one more empty and one-byte record.
    with batch.open("a", encoding="utf-8") as output:
        output.write("0\t18446744073709551615\t8\t0\t-\n")
        output.write("0\t18446744073709551614\t8\t1\tff\n")

    direct = work / "direct"
    run([str(gsbk), "run", "--batch", str(batch), "--notices", str(notices), "--out", str(direct), "--quiet"])
    verify_direct = run(
        [
            args.python,
            str(root / "tools/verify_snapshot.py"),
            "--snapshot",
            str(direct),
            "--batch",
            str(batch),
            "--notices",
            str(notices),
            "--gsbk",
            str(gsbk),
            "--example-tag",
            "18446744073709551615",
            "--example-tag",
            "18446744073709551613",
        ]
    )
    direct_report = json.loads(verify_direct.stdout)

    spool = work / "spool"
    chunk_dir = work / "chunks"
    chunks = split_file(batch, chunk_dir, 7)
    # Stage bytes out of order and interleave the abort notification.
    order = (4, 0, 6, 2, 5, 1, 3)
    for position in order:
        path, offset = chunks[position]
        if position == 2:
            run([str(gsbk), "abort", "--spool", str(spool), "--file", str(notices), "--quiet"])
        run(
            [
                str(gsbk),
                "stage",
                "--spool",
                str(spool),
                "--chunk",
                str(path),
                "--offset",
                str(offset),
                "--quiet",
            ]
        )
    chunked = work / "chunked"
    run([str(gsbk), "finalize", "--spool", str(spool), "--out", str(chunked), "--quiet"])
    verify_chunked = run(
        [
            args.python,
            str(root / "tools/verify_snapshot.py"),
            "--snapshot",
            str(chunked),
            "--batch",
            str(batch),
            "--notices",
            str(notices),
            "--gsbk",
            str(gsbk),
            "--example-tag",
            "18446744073709551615",
        ]
    )
    chunked_report = json.loads(verify_chunked.stdout)
    comparisons = compare_snapshot(direct, chunked)

    before = sha256(chunked / "results.tsv")
    run([str(gsbk), "finalize", "--spool", str(spool), "--out", str(chunked), "--quiet"])
    after = sha256(chunked / "results.tsv")
    query = json.loads(
        run([str(gsbk), "query", "--out", str(chunked), "--tag", "18446744073709551615"]).stdout
    )
    missing_query = json.loads(
        run([str(gsbk), "query", "--out", str(chunked), "--tag", "18446744073709551612"]).stdout
    )
    late_chunk = work / "late-segment.bin"
    late_chunk.write_text("0\t123456789\t1\t0\t-\n", encoding="utf-8")
    late_stage = subprocess.run(
        [
            str(gsbk),
            "stage",
            "--spool",
            str(spool),
            "--chunk",
            str(late_chunk),
            "--offset",
            str(batch.stat().st_size),
            "--quiet",
        ],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )

    checks = {
        "direct_verification_zero_mismatch": direct_report["ok"],
        "chunked_verification_zero_mismatch": chunked_report["ok"],
        "chunked_business_files_identical": all(comparisons.values()),
        "refinalize_does_not_rewrite_results": before == after,
        "full_range_tag_query_exact": query.get("registered") is True
        and query.get("tag") == 18446744073709551615,
        "unregistered_tag_explicit": missing_query.get("registered") is False
        and missing_query.get("conclusion") == "NOT_REGISTERED",
        "late_segment_after_seal_rejected": late_stage.returncode != 0
        and "sealed" in late_stage.stderr.lower(),
    }
    report = {
        "ok": all(checks.values()),
        "instructions": args.instructions + 2,
        "channels": args.channels,
        "checks": checks,
        "snapshot_file_comparisons": comparisons,
        "direct_verify": direct_report,
        "chunked_verify": chunked_report,
        "query": query,
        "unregistered_query": missing_query,
    }
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2))
    if temporary is not None:
        temporary.cleanup()
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
