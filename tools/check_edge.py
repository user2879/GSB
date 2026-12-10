#!/usr/bin/env python3
"""Business-state checks for missing/invalid descriptors and empty batches.

Runs reed_cli over the tiny edge corpus produced by
``tools/generate_batch.py edge --out-dir <dir>`` (files land in ``<dir>/edge``)
plus a zero-byte file, and asserts every clause-7/8 requirement:

  * every invocation exits 0 (business anomalies are never process errors);
  * the summary carries an explicit batch_state and batch_anomaly_count;
  * explainable sibling sequences still get complete OK offsets;
  * empty sequences get EMPTY_SEQUENCE markers without offsets;
  * empty / comment-only batches get their own state and anomaly counts and
    produce an empty result file.

Stdlib only.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path


def brute_offset(values: list[int]) -> int:
    n = len(values)
    best = 0
    for start in range(1, n):
        for k in range(n):
            left = values[(start + k) % n]
            right = values[(best + k) % n]
            if left < right:
                best = start
                break
            if left > right:
                break
    return best


def read_results(path: Path) -> list[dict]:
    rows = []
    if not path.exists():
        return rows
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line:
            rows.append(json.loads(line))
    return rows


def run_cli(cli: Path, batch: Path, work_dir: Path, name: str) -> tuple[int, dict, list[dict], str]:
    out = work_dir / f"{name}.out.jsonl"
    summary = work_dir / f"{name}.summary.json"
    proc = subprocess.run(
        [str(cli), "run", "--input", str(batch), "--output", str(out),
         "--summary", str(summary), "--threads", "1"],
        capture_output=True, text=True)
    rows = read_results(out)
    summary_data = json.loads(summary.read_text(encoding="utf-8")) if summary.exists() else {}
    return proc.returncode, summary_data, rows, proc.stderr


EXPECTATIONS = {
    "ok_mixed": {
        "state": "OK", "anomaly": 0, "total": 3, "ok": 3, "empty": 0,
        "offsets": {"edge-single": (0, 1), "edge-all": (0, 3),
                    "edge-per": (0, 4)},
    },
    "bad_description": {
        "state": "DESCRIPTION_INVALID", "anomaly": 1, "total": 2, "ok": 2,
        "empty": 0,
        "offsets": {"seq-a": (brute_offset([4, 4, 1, 4]), 4),
                    "seq-b": (brute_offset([1, 2, 3, 1, 2, 3]), 6)},
        "issue_substrings": ["SAMPLE_RATE_OUT_OF_RANGE", "TARGET_FREQUENCY_MISSING"],
    },
    "missing_description": {
        "state": "DESCRIPTION_INVALID", "anomaly": 1, "total": 1, "ok": 1,
        "empty": 0,
        "offsets": {"only-seq": (brute_offset([9, 8, 7]), 3)},
        "issue_substrings": ["SAMPLE_RATE_MISSING", "TARGET_FREQUENCY_MISSING"],
    },
    "empty_sequences": {
        "state": "OK", "anomaly": 0, "total": 4, "ok": 2, "empty": 2,
        "offsets": {"before": (brute_offset([1, 0, 1]), 3),
                    "after": (brute_offset([2, 2, 1, 2, 2]), 5)},
        "empty_ids": ["empty-one", "empty-two"],
        "processed_elements": 8,
    },
    "empty_batch": {
        "state": "DESCRIPTION_INVALID_AND_EMPTY_BATCH", "anomaly": 2,
        "total": 0, "ok": 0, "empty": 0, "result_rows": 0,
    },
    "empty_batch_bad_desc": {
        "state": "DESCRIPTION_INVALID_AND_EMPTY_BATCH", "anomaly": 2,
        "total": 0, "ok": 0, "empty": 0, "result_rows": 0,
        "issue_substrings": ["SAMPLE_RATE_OUT_OF_RANGE",
                             "TARGET_FREQUENCY_OUT_OF_RANGE"],
    },
    "zero_byte": {
        "state": "DESCRIPTION_INVALID_AND_EMPTY_BATCH", "anomaly": 2,
        "total": 0, "ok": 0, "empty": 0, "result_rows": 0,
    },
}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    root = Path(__file__).resolve().parent.parent
    parser.add_argument("--cli", type=Path, default=root / "build" / "reed_cli")
    parser.add_argument("--edge-dir", type=Path, required=True,
                        help="directory containing the six edge .batch files")
    parser.add_argument("--work-dir", type=Path, default=root / "work" / "edge_check")
    parser.add_argument("--json-report", type=Path)
    args = parser.parse_args(argv)

    if not args.cli.exists():
        raise SystemExit(f"CLI not found: {args.cli} (build first)")
    args.work_dir.mkdir(parents=True, exist_ok=True)

    zero_path = args.work_dir / "zero_byte.batch"
    zero_path.write_bytes(b"")
    batch_paths = {
        name: args.edge_dir / f"{name}.batch"
        for name in EXPECTATIONS if name != "zero_byte"
    }
    batch_paths["zero_byte"] = zero_path

    failures: list[str] = []
    report_rows = []
    for name, expected in EXPECTATIONS.items():
        batch = batch_paths[name]
        if not batch.exists():
            failures.append(f"{name}: batch file missing: {batch}")
            continue
        code, summary, rows, stderr = run_cli(args.cli, batch, args.work_dir, name)
        problems = []
        if code != 0:
            problems.append(f"exit code {code}: {stderr[-500:]}")
        if summary.get("batch_state") != expected["state"]:
            problems.append(f"batch_state={summary.get('batch_state')!r} "
                            f"expected {expected['state']!r}")
        if summary.get("batch_anomaly_count") != expected["anomaly"]:
            problems.append(f"batch_anomaly_count={summary.get('batch_anomaly_count')} "
                            f"expected {expected['anomaly']}")
        if summary.get("sequence_count") != expected["total"]:
            problems.append(f"sequence_count={summary.get('sequence_count')} "
                            f"expected {expected['total']}")
        if summary.get("ok_sequence_count") != expected["ok"]:
            problems.append(f"ok_sequence_count={summary.get('ok_sequence_count')} "
                            f"expected {expected['ok']}")
        if summary.get("empty_sequence_count") != expected["empty"]:
            problems.append(f"empty_sequence_count={summary.get('empty_sequence_count')} "
                            f"expected {expected['empty']}")
        if "processed_elements" in expected and \
                summary.get("processed_elements") != expected["processed_elements"]:
            problems.append(f"processed_elements={summary.get('processed_elements')} "
                            f"expected {expected['processed_elements']}")
        issues = summary.get("description", {}).get("issues", [])
        for fragment in expected.get("issue_substrings", []):
            if not any(fragment in issue for issue in issues):
                problems.append(f"description issues={issues} missing {fragment!r}")
        by_id = {row.get("id"): row for row in rows}
        for seq_id, (offset, length) in expected.get("offsets", {}).items():
            row = by_id.get(seq_id)
            if row is None:
                problems.append(f"result missing id {seq_id}")
                continue
            if row.get("status") != "OK" or row.get("offset") != offset or \
                    row.get("length") != length:
                problems.append(f"{seq_id}: row={row} expected offset={offset} length={length}")
        for seq_id in expected.get("empty_ids", []):
            row = by_id.get(seq_id)
            if row is None or row.get("status") != "EMPTY_SEQUENCE" or \
                    row.get("offset") is not None or row.get("length") != 0:
                problems.append(f"{seq_id}: expected EMPTY_SEQUENCE marker, got {row}")
        if expected.get("result_rows") is not None and len(rows) != expected["result_rows"]:
            problems.append(f"result rows={len(rows)} expected {expected['result_rows']}")
        status = "PASS" if not problems else "FAIL"
        report_rows.append({"case": name, "status": status,
                            "batch_state": summary.get("batch_state"),
                            "anomaly_count": summary.get("batch_anomaly_count"),
                            "problems": problems})
        print(f"[edge] {name:24s} {status} state={summary.get('batch_state')} "
              f"anomaly={summary.get('batch_anomaly_count')} "
              f"seqs={summary.get('sequence_count')}")
        for problem in problems:
            print(f"    - {problem}", file=sys.stderr)
            failures.append(f"{name}: {problem}")

    report = {"cases": report_rows, "passed": not failures,
              "failure_count": len(failures)}
    if args.json_report:
        args.json_report.write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8")
    if failures:
        print(f"[edge] FAILED with {len(failures)} problem(s)", file=sys.stderr)
        return 1
    print("[edge] OK: all business-state and anomaly cases pass with exit 0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
