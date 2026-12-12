#!/usr/bin/env python3
"""CTest 冒烟测试：生成 tiny 语料 → 运行归档二进制 → 校验关键产物与切块一致性。

由 CMake 的 calbatch-smoke 测试调用：
    python3 tools/smoke_test.py --binary <calbatch_archive> \
                                --generator tools/generate_corpus.py \
                                --work-dir <build>/smoke-work
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

TABLES = [
    "station_summary.tsv",
    "batch_summary.tsv",
    "differences.tsv",
    "classifications.tsv",
    "classifications.jsonl",
]

REQUIRED_OUTPUTS = TABLES + [
    "summary.json",
    "archive_report.txt",
]


def run_command(cmd, timeout=120):
    proc = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        timeout=timeout,
        check=False,
    )
    return proc


def fail(message: str, proc: subprocess.CompletedProcess | None = None) -> int:
    print(f"SMOKE FAIL: {message}", file=sys.stderr)
    if proc is not None:
        print("--- stdout ---\n" + proc.stdout, file=sys.stderr)
        print("--- stderr ---\n" + proc.stderr, file=sys.stderr)
    return 1


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True)
    parser.add_argument("--generator", required=True)
    parser.add_argument("--work-dir", required=True)
    args = parser.parse_args()

    binary = Path(args.binary).resolve()
    generator = Path(args.generator).resolve()
    work_dir = Path(args.work_dir).resolve()
    work_dir.mkdir(parents=True, exist_ok=True)

    if not binary.is_file():
        return fail(f"归档二进制不存在: {binary}")
    if not generator.is_file():
        return fail(f"生成器不存在: {generator}")

    corpus = work_dir / "corpus"
    gen_proc = run_command(
        [sys.executable, str(generator), "--profile", "tiny", "--work-dir", str(corpus)]
    )
    if gen_proc.returncode != 0:
        return fail("tiny 语料生成失败", gen_proc)
    try:
        gen_summary = json.loads(gen_proc.stdout.strip().splitlines()[-1])
    except (json.JSONDecodeError, IndexError) as error:
        return fail(f"生成器输出不是 JSON 行: {error}; stdout={gen_proc.stdout!r}")
    if gen_summary.get("totals", {}).get("accepted") != 6:
        return fail(f"tiny 语料事实计数异常: {gen_summary['totals']}")

    ledger = corpus / "ledger.tsv"
    data_dir = corpus / "data"

    out_mib = work_dir / "out-1mib"
    cmd_mib = [
        str(binary),
        "archive",
        "--input",
        str(data_dir),
        "--manifest",
        str(ledger),
        "--out",
        str(out_mib),
        "--chunk-size",
        "1MiB",
    ]
    proc = run_command(cmd_mib, timeout=60)
    if proc.returncode != 0:
        return fail("默认切块归档退出码非 0", proc)

    try:
        result_line = proc.stdout.strip().splitlines()[-1]
        result = json.loads(result_line)
    except (json.JSONDecodeError, IndexError) as error:
        return fail(f"二进制 stdout 不是机器可读 JSON: {error}; stdout={proc.stdout!r}")

    for name in REQUIRED_OUTPUTS:
        if not (out_mib / name).is_file():
            return fail(f"缺少输出产物 {name}")

    summary = json.loads((out_mib / "summary.json").read_text(encoding="utf-8"))
    counts = summary["counts"]
    expected_counts = {
        "accepted_records": 6,
        "zero_measurement_sectors": 1,
        "truncated_tail_fragments": 1,
        "malformed_records": 0,
        "complete_64b_blocks": 7,
        "stations": 2,
        "batch_conclusions": 2,
        "cross_file_batches": 2,
        "duplicate_batch_conclusions": 0,
        "identity_difference": 0,
        "anomalous_stations": 0,
        "matched_stations": 2,
    }
    for key, expected in expected_counts.items():
        if counts.get(key) != expected:
            return fail(f"summary.counts.{key} = {counts.get(key)!r}, 期望 {expected}")

    if not result.get("ok"):
        return fail(f"stdout 摘要 ok 非 true: {result}")
    if result["identity_difference"] != 0 or result["duplicate_batch_conclusions"] != 0:
        return fail("恒等式或重复批次数不成立")

    classifications = (out_mib / "classifications.tsv").read_text(encoding="utf-8")
    if "ZERO_MEASUREMENT_SECTOR" not in classifications:
        return fail("分类表缺少 ZERO_MEASUREMENT_SECTOR")
    if "TRUNCATED_TAIL_RECORD" not in classifications:
        return fail("分类表缺少 TRUNCATED_TAIL_RECORD")
    if "false" not in classifications:
        return fail("分类表缺少 admissible=false 标记")

    station_lines = (out_mib / "station_summary.tsv").read_text(encoding="utf-8").splitlines()
    if len(station_lines) != 3:  # 表头 + 2 站
        return fail(f"station_summary 行数异常: {len(station_lines)}")
    for line in station_lines[1:]:
        fields = line.split("\t")
        # 列序: ... count_match=9 batch_set_match=10 match=11 action_code=12
        if fields[9] != "1" or fields[10] != "1" or fields[11] != "1":
            return fail(f"tiny 干净站点未全部吻合: {line}")
        if fields[12] != "ALL_MATCH":
            return fail(f"tiny 站点动作不是 ALL_MATCH: {line}")

    # 用 4 KiB 后缀语法再跑一次，要求四张语义表逐字节一致。
    out_4k = work_dir / "out-4kib"
    proc_4k = run_command(
        [
            str(binary),
            "--input",
            str(data_dir),
            "--manifest",
            str(ledger),
            "--out",
            str(out_4k),
            "--chunk-size",
            "4KiB",
        ],
        timeout=60,
    )
    if proc_4k.returncode != 0:
        return fail("4KiB 切块归档退出码非 0", proc_4k)
    for name in TABLES:
        first = (out_mib / name).read_bytes()
        second = (out_4k / name).read_bytes()
        if first != second:
            return fail(f"切块变化导致输出不一致: {name}")

    print("SMOKE OK: tiny corpus, counts/classification/chunk-invariance verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
