#!/usr/bin/env python3
"""CAL64 计量校准归档工程端到端验收（仅 Python 标准库）。

覆盖题面 8 条业务要求的可执行校验：
  * ctest：C++ 成帧/格式/清单/聚合单测 + tiny smoke；
  * edge 故障矩阵：逐站逐批计数、超限、三类分类偏移、差异动作、异常站点全覆盖；
  * 切块矩阵 4 KiB..8 MiB（含非对齐 4097/65537）语义表逐字节一致；
  * stress 规格语料（默认 20x20 MiB=400 MiB、20 文件、25 站批键）验证
    条数吻合率、恒等式、跨文件合并，并按子进程墙钟 + 峰值 RSS 判定
    组合 A（<=22 s/<=128 MiB）或组合 B（<=38 s/<=72 MiB）；
  * stress 下额外跑 4 KiB 与 8 MiB 切块并比较语义表。
"""

from __future__ import annotations

import argparse
import csv
import json
import os
import subprocess
import sys
import time
from collections import Counter
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

REPO_ROOT = Path(__file__).resolve().parent.parent
GENERATOR = REPO_ROOT / "tools" / "generate_corpus.py"

SEMANTIC_TABLES = [
    "station_summary.tsv",
    "batch_summary.tsv",
    "differences.tsv",
    "classifications.tsv",
    "classifications.jsonl",
]

EDGE_CHUNKS = [4096, 4097, 65537, 1048576, 8388608]
BASELINE_CHUNK = 1048576

BAND_A_SECONDS = 22.0
BAND_A_RSS_KIB = 128 * 1024
BAND_B_SECONDS = 38.0
BAND_B_RSS_KIB = 72 * 1024


class AcceptanceError(Exception):
    pass


class Recorder:
    def __init__(self) -> None:
        self.checks: List[Dict[str, Any]] = []
        self.failures: List[str] = []
        self.metrics: Dict[str, Any] = {}

    def check(self, name: str, ok: bool, detail: str = "") -> bool:
        self.checks.append({"name": name, "ok": bool(ok), "detail": detail})
        if ok:
            print(f"  [ok]   {name}" + (f" - {detail}" if detail else ""))
        else:
            message = f"{name}: {detail}" if detail else name
            self.failures.append(message)
            print(f"  [FAIL] {message}")
        return bool(ok)

    def section(self, title: str) -> None:
        print(f"\n=== {title} ===")


def run_process(cmd: List[str], timeout: Optional[int] = None,
                cwd: Optional[Path] = None) -> subprocess.CompletedProcess:
    print(f"$ {' '.join(str(part) for part in cmd)}")
    proc = subprocess.run(
        cmd, cwd=str(cwd) if cwd else None,
        capture_output=True, text=True, timeout=timeout, check=False,
    )
    if proc.returncode != 0:
        sys.stdout.write(proc.stdout or "")
        sys.stderr.write(proc.stderr or "")
        raise AcceptanceError(
            f"命令退出码 {proc.returncode}: {' '.join(str(c) for c in cmd)}"
        )
    return proc


def load_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="utf-8"))


def read_tsv_rows(path: Path) -> List[Dict[str, str]]:
    with path.open("r", encoding="utf-8", newline="") as handle:
        return list(csv.DictReader(handle, delimiter="\t"))


def read_jsonl(path: Path) -> List[dict]:
    entries = []
    if not path.exists():
        return entries
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line:
            entries.append(json.loads(line))
    return entries


def generate_corpus(profile: str, work_dir: Path,
                   extra_args: Optional[List[str]] = None) -> Path:
    work_dir.mkdir(parents=True, exist_ok=True)
    cmd = [sys.executable, str(GENERATOR), "--profile", profile,
           "--work-dir", str(work_dir)]
    if extra_args:
        cmd.extend(extra_args)
    proc = run_process(cmd, timeout=900)
    info = json.loads(proc.stdout.strip().splitlines()[-1])
    print(f"  语料 {profile}: {info['files']} 文件 / {info['input_bytes']} 字节 / "
          f"totals={info['totals']}")
    return work_dir


def run_archive(binary: Path, corpus: Path, out_dir: Path,
                chunk: Optional[int] = None, timeout: int = 600) -> Dict[str, Any]:
    cmd = [
        str(binary), "--input", str(corpus / "data"),
        "--manifest", str(corpus / "ledger.tsv"),
        "--out", str(out_dir),
    ]
    if chunk is not None:
        cmd.extend(["--chunk-size", str(chunk)])
    started = time.perf_counter()
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, check=False)
    wall = time.perf_counter() - started
    if proc.returncode != 0:
        sys.stdout.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        raise AcceptanceError(f"归档进程失败 rc={proc.returncode}, out={out_dir}")
    stdout_summary = json.loads(proc.stdout.strip().splitlines()[-1])
    summary = load_json(out_dir / "summary.json")
    return {"wall": wall, "stdout": stdout_summary, "summary": summary, "out": out_dir}


def band_verdict(wall_seconds: float, rss_kib: int) -> Tuple[bool, bool, str]:
    band_a = wall_seconds <= BAND_A_SECONDS and rss_kib <= BAND_A_RSS_KIB
    band_b = wall_seconds <= BAND_B_SECONDS and rss_kib <= BAND_B_RSS_KIB
    if band_a:
        return True, band_b, "A_FAST_22S_128MIB"
    if band_b:
        return False, True, "B_LOW_MEM_38S_72MIB"
    return False, False, "NONE"


def ensure_build_and_tests(args: argparse.Namespace, rec: Recorder) -> Path:
    build_dir = Path(args.build_dir)
    if not build_dir.is_absolute():
        build_dir = REPO_ROOT / build_dir
    binary = build_dir / "calbatch_archive"

    need_configure = (args.build or not binary.exists()
                      or not (build_dir / "CMakeCache.txt").exists())
    if need_configure and not args.skip_build:
        rec.section("构建 C++17 Release")
        run_process([
            "cmake", "-S", str(REPO_ROOT), "-B", str(build_dir),
            "-DCMAKE_BUILD_TYPE=Release",
        ], timeout=300)
        run_process([
            "cmake", "--build", str(build_dir),
            "-j", str(os.cpu_count() or 4),
        ], timeout=900)

    rec.check("归档二进制存在", binary.is_file(), str(binary))

    if not args.skip_ctest:
        rec.section("CTest（核心单测 + smoke）")
        proc = run_process(
            ["ctest", "--test-dir", str(build_dir), "--output-on-failure"],
            timeout=300,
        )
        tail = "\n".join(proc.stdout.strip().splitlines()[-8:])
        rec.check("ctest 全部通过", "100% tests passed" in proc.stdout,
                  tail.replace("\n", " | "))
    return binary


def check_count_identity(rec: Recorder, tag: str, run: Dict[str, Any],
                         expected_counts: Optional[Dict[str, int]] = None) -> Dict[str, Any]:
    counts = run["summary"]["counts"]
    rec.check(f"{tag} identity_difference=0", counts["identity_difference"] == 0,
               str(counts["identity_difference"]))
    rec.check(f"{tag} duplicate_batch_conclusions=0",
              counts["duplicate_batch_conclusions"] == 0,
              str(counts["duplicate_batch_conclusions"]))
    if expected_counts:
        for key, expected in expected_counts.items():
            actual = counts.get(key)
            rec.check(f"{tag} {key}={expected}", actual == expected,
                      f"actual={actual}")
    return counts


def verify_edge(rec: Recorder, binary: Path, work_root: Path) -> Dict[str, Any]:
    rec.section("Edge 故障注入矩阵 + 切块一致性（要求 3/5/6/7）")
    corpus = generate_corpus("edge", work_root / "edge-corpus")
    truth = load_json(corpus / "truth.json")

    runs: Dict[int, Dict[str, Any]] = {}
    for chunk in EDGE_CHUNKS:
        runs[chunk] = run_archive(
            binary, corpus, work_root / "edge-runs" / f"chunk-{chunk}", chunk
        )

    baseline = runs[BASELINE_CHUNK]
    base_dir: Path = baseline["out"]
    base_counts = baseline["summary"]["counts"]
    metrics: Dict[str, Any] = {"chunk_runs": []}

    for chunk in EDGE_CHUNKS:
        run_dir: Path = runs[chunk]["out"]
        count_same = runs[chunk]["summary"]["counts"] == base_counts
        rec.check(f"edge chunk={chunk} 计数摘要与基线一致", count_same)
        for name in SEMANTIC_TABLES:
            same = (base_dir / name).read_bytes() == (run_dir / name).read_bytes()
            rec.check(f"edge chunk={chunk} 表一致 {name}", same)
        metrics["chunk_runs"].append({
            "chunk": chunk,
            "wall_seconds": round(runs[chunk]["wall"], 6),
            "peak_rss_kib": runs[chunk]["stdout"]["peak_rss_kib"],
        })

    totals = truth["totals"]
    expected_counts = {
        "complete_64b_blocks": totals["complete_blocks"],
        "accepted_records": totals["accepted"],
        "zero_measurement_sectors": totals["zero_sectors"],
        "truncated_tail_fragments": totals["tail_fragments"],
        "malformed_records": totals["malformed_records"],
        "stations": len(truth["stations"]),
        "batch_conclusions": sum(len(st["batches"]) for st in truth["stations"].values()),
        "cross_file_batches": len(truth["cross_file_batches"]),
    }
    check_count_identity(rec, "edge 基线", baseline, expected_counts)

    batch_rows = {
        (row["station_id"], row["batch_id"]): row
        for row in read_tsv_rows(base_dir / "batch_summary.tsv")
    }
    station_rows = {
        row["station_id"]: row for row in read_tsv_rows(base_dir / "station_summary.tsv")
    }
    misattributed = 0
    for sid, station in truth["stations"].items():
        srow = station_rows.get(sid)
        rec.check(f"edge 站点 {sid} 出现在 station_summary", srow is not None)
        if srow is None:
            continue
        rec.check(
            f"edge 站点 {sid} 采信条数={station['expected_accepted_records']}",
            int(srow["observed_records"]) == station["expected_accepted_records"],
            f"engine={srow['observed_records']}",
        )
        rec.check(
            f"edge 站点 {sid} 动作={station['station_action']}",
            srow["action_code"] == station["station_action"],
            f"engine={srow['action_code']}",
        )
        rec.check(
            f"edge 站点 {sid} count_match 设计值={station['count_match_design']}",
            srow["count_match"] == ("1" if station["count_match_design"] else "0"),
            f"engine={srow['count_match']}",
        )
        for bid, batch in station["batches"].items():
            brow = batch_rows.get((sid, bid))
            rec.check(f"edge 站批 {sid}/{bid} 出现在 batch_summary", brow is not None)
            if brow is None:
                misattributed += batch["accepted"]
                continue
            if int(brow["accepted_records"]) != batch["accepted"]:
                misattributed += abs(int(brow["accepted_records"]) - batch["accepted"])
            rec.check(
                f"edge 站批 {sid}/{bid} accepted={batch['accepted']}",
                int(brow["accepted_records"]) == batch["accepted"],
                f"engine={brow['accepted_records']}",
            )
            rec.check(
                f"edge 站批 {sid}/{bid} over_limit={batch['over_limit_observed']}",
                int(brow["observed_over_limit"]) == batch["over_limit_observed"],
                f"engine={brow['observed_over_limit']}",
            )
            rec.check(
                f"edge 站批 {sid}/{bid} zero={batch['zero_sectors']}",
                int(brow["zero_sectors"]) == batch["zero_sectors"],
            )
            rec.check(
                f"edge 站批 {sid}/{bid} tail={batch['tail_fragments']}",
                int(brow["tail_fragments"]) == batch["tail_fragments"],
            )
            rec.check(
                f"edge 站批 {sid}/{bid} malformed={batch['malformed']}",
                int(brow["malformed_records"]) == batch["malformed"],
            )
            rec.check(
                f"edge 站批 {sid}/{bid} cross_file={batch['cross_file']}",
                brow["cross_file"] == ("1" if batch["cross_file"] else "0"),
                f"engine={brow['cross_file']} files={brow['source_files']}",
            )
    rec.check("edge 交错/延续混合下站点归属错位记录数=0", misattributed == 0,
             f"misattributed={misattributed}")

    diff_rows = read_tsv_rows(base_dir / "differences.tsv")
    diff_map = {(r["station_id"], r["batch_id"]): r for r in diff_rows}
    expected_diffs = truth["expected_differences"]
    expected_keys = {
        (str(d["station_id"]), str(d["batch_id"])) for d in expected_diffs
    }
    actual_keys = set(diff_map)
    rec.check(
        "edge differences 键集合恰好等于注入异常集合",
        actual_keys == expected_keys,
        f"missing={sorted(expected_keys - actual_keys)} "
        f"extra={sorted(actual_keys - expected_keys)}",
    )
    field_map = {
        "issue_type": "issue_type",
        "action_code": "action_code",
        "expected_records": "expected_records",
        "observed_records": "observed_records",
        "record_delta": "record_delta",
        "expected_over_limit": "expected_over_limit",
        "observed_over_limit": "observed_over_limit",
        "over_limit_delta": "over_limit_delta",
    }
    for expected in expected_diffs:
        key = (str(expected["station_id"]), str(expected["batch_id"]))
        row = diff_map.get(key)
        rec.check(f"edge 差异 {key} 行存在", row is not None)
        if row is None:
            continue
        for truth_field, tsv_field in field_map.items():
            actual_value = row[tsv_field]
            expected_value = expected[truth_field]
            if isinstance(expected_value, int):
                ok = int(actual_value) == expected_value
                detail = f"engine={actual_value} truth={expected_value}"
            else:
                ok = actual_value == expected_value
                detail = f"engine={actual_value} truth={expected_value}"
            rec.check(f"edge 差异 {key} {truth_field}", ok, detail)

    diff_stations = {r["station_id"] for r in diff_rows}
    expected_anom_stations = {
        sid for sid, station in truth["stations"].items()
        if station["station_action"] != "ALL_MATCH"
    }
    rec.check(
        "edge 差异明细覆盖全部异常站点（覆盖缺失=0）",
        diff_stations == expected_anom_stations
        and base_counts["anomalous_stations"] == len(expected_anom_stations),
        f"diff_stations={sorted(diff_stations)} truth={sorted(expected_anom_stations)} "
        f"summary_anom={base_counts['anomalous_stations']}",
    )
    tail_station = station_rows.get("3201")
    rec.check(
        "edge 尾部可修补站点给出 REPAIR_FILE_TAIL_ONLY",
        tail_station is not None and tail_station["action_code"] == "REPAIR_FILE_TAIL_ONLY",
    )
    full_stations = {
        sid for sid, row in station_rows.items()
        if row["action_code"] == "REQUEST_FULL_BATCH_RETRANSMISSION"
    }
    rec.check(
        "edge 漏传/缺额/未登记站点要求整批补传",
        {"3301", "3501", "3601"} <= full_stations,
        f"full={sorted(full_stations)}",
    )

    cls_entries = read_jsonl(base_dir / "classifications.jsonl")

    def canon(entry: dict) -> Tuple[Any, ...]:
        return (
            entry["category"], entry["file_name"], entry["start_offset"],
            entry["end_offset"], bool(entry["has_station_id"]),
            entry["station_id"], bool(entry["has_batch_id"]),
            entry["batch_id"], bool(entry["admissible"]),
        )

    actual_counter = Counter(canon(entry) for entry in cls_entries)
    expected_counter: Counter = Counter()
    for item in truth["classifications"]:
        expected_counter[(
            item["category"], item["file_name"], item["start_offset"],
            item["end_offset"], item["has_station"], item["station_id"],
            item["has_batch"], item["batch_id"], False,
        )] += 1
    rec.check(
        "edge classifications 与 truth 类别/偏移/站批多重集合完全一致",
        actual_counter == expected_counter,
        f"actual_only={list((actual_counter - expected_counter).elements())} "
        f"missing={list((expected_counter - actual_counter).elements())}",
    )
    kind_counter = Counter(e["category"] for e in cls_entries)
    rec.check(
        "edge 分类数量 zero/tail/malformed 与 truth 一致",
        kind_counter == Counter({
            "ZERO_MEASUREMENT_SECTOR": totals["zero_sectors"],
            "TRUNCATED_TAIL_RECORD": totals["tail_fragments"],
            "MALFORMED_RECORD": totals["malformed_records"],
        }),
        str(dict(kind_counter)),
    )
    file_sizes = {f["name"]: f["bytes"] for f in truth["files"]}
    boundary_ok = True
    zero_boundary_ok = True
    admissible_ok = True
    for entry in cls_entries:
        size = file_sizes.get(entry["file_name"], 0)
        if not (0 <= entry["start_offset"] < entry["end_offset"] <= size):
            boundary_ok = False
        if entry["admissible"] is not False:
            admissible_ok = False
        if entry["category"] == "ZERO_MEASUREMENT_SECTOR":
            if entry["measurement_start_offset"] != entry["start_offset"] + 24:
                zero_boundary_ok = False
            if entry["measurement_end_offset"] != entry["end_offset"]:
                zero_boundary_ok = False
    rec.check("edge 所有分类偏移落在文件边界内且长度正确", boundary_ok)
    rec.check("edge 全零扇区测量区偏移为 start+24 .. end", zero_boundary_ok)
    rec.check("edge 所有分类条目 admissible=false（不可采信）", admissible_ok)

    ledger_station_rows = [
        row for row in station_rows.values() if row["in_manifest"] == "1"
    ]
    count_match = sum(1 for row in ledger_station_rows if row["count_match"] == "1")
    chunk_table_diffs = 0
    for chunk in EDGE_CHUNKS:
        if chunk == BASELINE_CHUNK:
            continue
        for name in SEMANTIC_TABLES:
            if (base_dir / name).read_bytes() != (runs[chunk]["out"] / name).read_bytes():
                chunk_table_diffs += 1
    metrics["edge_ledger_stations"] = len(ledger_station_rows)
    metrics["edge_count_match_stations"] = count_match
    metrics["edge_injected_anomalies_detected"] = len(expected_anom_stations)
    metrics["edge_chunk_table_differences"] = chunk_table_diffs
    rec.check("edge 切块语义差异总数=0（要求 5）", chunk_table_diffs == 0)
    return metrics


def verify_stress(rec: Recorder, binary: Path, work_root: Path,
                  args: argparse.Namespace) -> Dict[str, Any]:
    rec.section("Stress 规格规模性能与一致性（要求 1/2/4/5/8）")
    if args.quick_stress:
        extra = ["--stress-files", "25", "--stress-mib-per-file", "8"]
        scale_label = "quick 25x8MiB=200MiB"
    else:
        extra = [
            "--stress-files", str(args.stress_files),
            "--stress-mib-per-file", str(args.stress_mib_per_file),
        ]
        scale_label = f"{args.stress_files}x{args.stress_mib_per_file}MiB"
    print(f"  规模剖面: {scale_label}")
    corpus = generate_corpus("stress", work_root / "stress-corpus", extra)
    truth = load_json(corpus / "truth.json")
    input_bytes = sum(f["bytes"] for f in truth["files"])

    metrics: Dict[str, Any] = {
        "scale": scale_label,
        "input_bytes": input_bytes,
        "timed_attempts": [],
        "chunk_variants": [],
        "band_passed": False,
        "selected_band": "NONE",
    }

    attempts: List[Dict[str, Any]] = []
    best: Optional[Dict[str, Any]] = None
    for attempt in range(max(1, args.timing_attempts)):
        run = run_archive(
            binary, corpus, work_root / f"stress-time-{attempt}", BASELINE_CHUNK
        )
        attempts.append(run)
        wall = run["wall"]
        rss_kib = int(run["stdout"]["peak_rss_kib"])
        band_a, band_b, band = band_verdict(wall, rss_kib)
        metrics["timed_attempts"].append({
            "attempt": attempt,
            "wall_seconds": round(wall, 4),
            "internal_elapsed_seconds": run["summary"].get("timing_seconds"),
            "peak_rss_kib": rss_kib,
            "peak_rss_mib": round(rss_kib / 1024.0, 2),
            "band_a": band_a,
            "band_b": band_b,
            "selected_band_internal": run["summary"].get("selected_performance_band"),
        })
        print(f"  计时轮 {attempt}: 墙钟 {wall:.3f}s, 峰值 RSS {rss_kib / 1024:.1f} MiB, "
              f"A={band_a} B={band_b}")
        if best is None or wall < best["wall"]:
            best = run
        if band_a or band_b:
            metrics["band_passed"] = True
            metrics["selected_band"] = band

    rec.check(
        "stress 端到端落入组合 A(<=22s,<=128MiB) 或 B(<=38s,<=72MiB)",
        metrics["band_passed"],
        f"attempts={json.dumps(metrics['timed_attempts'], ensure_ascii=False)}",
    )

    expected_counts = {
        "files": len(truth["files"]),
        "input_bytes": input_bytes,
        "complete_64b_blocks": truth["totals"]["complete_blocks"],
        "accepted_records": truth["totals"]["accepted"],
        "zero_measurement_sectors": 0,
        "truncated_tail_fragments": 0,
        "malformed_records": 0,
        "stations": len(truth["stations"]),
        "batch_conclusions": sum(len(st["batches"]) for st in truth["stations"].values()),
        "cross_file_batches": len(truth["cross_file_batches"]),
        "duplicate_batch_conclusions": 0,
        "identity_difference": 0,
        "anomalous_stations": 0,
        "matched_stations": len(truth["stations"]),
        "matched_ledger_rows": len(truth["ledger"]),
    }
    for index, run in enumerate(attempts):
        check_count_identity(rec, f"stress 计时轮 {index}", run, expected_counts)

    baseline_run = attempts[0]
    base_dir: Path = baseline_run["out"]
    batch_rows = {
        (r["station_id"], r["batch_id"]): r
        for r in read_tsv_rows(base_dir / "batch_summary.tsv")
    }
    station_rows = read_tsv_rows(base_dir / "station_summary.tsv")
    per_key_ok = True
    for sid, station in truth["stations"].items():
        srow = next((r for r in station_rows if r["station_id"] == sid), None)
        if srow is None or int(srow["observed_records"]) != station["expected_accepted_records"]:
            per_key_ok = False
        for bid, batch in station["batches"].items():
            brow = batch_rows.get((sid, bid))
            if (brow is None or int(brow["accepted_records"]) != batch["accepted"]
                    or int(brow["observed_over_limit"]) != 0):
                per_key_ok = False
    rec.check("stress 全部站批逐批条数/超限与 truth 一致、归属零错位", per_key_ok)

    station_total = len(station_rows)
    station_match = sum(1 for r in station_rows if r["count_match"] == "1")
    batch_total = len(batch_rows)
    over_mismatch = sum(1 for r in batch_rows.values() if r["over_limit_match"] != "1")
    station_rate = station_match / station_total if station_total else 0.0
    over_rate = over_mismatch / batch_total if batch_total else 0.0
    metrics["station_count_agreement_rate"] = station_rate
    metrics["overlimit_batch_mismatch_rate"] = over_rate
    rec.check("stress 逐站条数吻合比例 >= 99.9%（要求 1）", station_rate >= 0.999,
              f"{station_match}/{station_total} = {station_rate:.4%}")
    rec.check("stress 超限不一致批次比例 <= 0.5%（要求 1）", over_rate <= 0.005,
              f"{over_mismatch}/{batch_total} = {over_rate:.4%}")

    diff_lines = (base_dir / "differences.tsv").read_text(encoding="utf-8").splitlines()
    cls_lines = (base_dir / "classifications.tsv").read_text(encoding="utf-8").splitlines()
    jsonl_entries = read_jsonl(base_dir / "classifications.jsonl")
    rec.check("stress 无差异行（全部登记吻合）", len(diff_lines) == 1,
              f"differences 数据行={len(diff_lines) - 1}")
    rec.check("stress 无分类条目（纯净满规模流）",
              len(cls_lines) == 1 and not jsonl_entries,
              f"classifications 数据行={len(cls_lines) - 1}, jsonl={len(jsonl_entries)}")

    for chunk in (4096, 8388608):
        run = run_archive(binary, corpus, work_root / f"stress-chunk-{chunk}", chunk)
        variant_counts = check_count_identity(rec, f"stress chunk={chunk}", run)
        table_diffs = []
        for name in SEMANTIC_TABLES:
            if (base_dir / name).read_bytes() != (run["out"] / name).read_bytes():
                table_diffs.append(name)
        rec.check(f"stress chunk={chunk} 五张语义表与基线完全一致", not table_diffs,
                  f"diff={table_diffs}")
        rss_kib = int(run["stdout"]["peak_rss_kib"])
        metrics["chunk_variants"].append({
            "chunk": chunk,
            "wall_seconds": round(run["wall"], 4),
            "peak_rss_kib": rss_kib,
            "peak_rss_mib": round(rss_kib / 1024.0, 2),
            "rss_ratio_of_band_b_cap": round(rss_kib / BAND_B_RSS_KIB, 3),
            "counts_identical": variant_counts == baseline_run["summary"]["counts"],
            "table_differences": len(table_diffs),
        })
        print(f"  切块 {chunk}: 墙钟 {run['wall']:.3f}s, RSS {rss_kib / 1024:.1f} MiB, "
              f"语义表差异 {len(table_diffs)}")

    base_rss = int(best["stdout"]["peak_rss_kib"]) if best else 0
    metrics["best_run_rss_ratio_a"] = round(base_rss / BAND_A_RSS_KIB, 3)
    metrics["best_run_rss_ratio_b"] = round(base_rss / BAND_B_RSS_KIB, 3)
    return metrics


def main() -> int:
    parser = argparse.ArgumentParser(description="CAL64 端到端验收")
    parser.add_argument("--build-dir", default="build")
    parser.add_argument("--work-dir", default="acceptance-work")
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--build", action="store_true",
                        help="即使二进制存在也重新 CMake 构建")
    parser.add_argument("--skip-ctest", action="store_true")
    parser.add_argument("--edge-only", action="store_true")
    parser.add_argument("--quick-stress", action="store_true",
                        help="开发用小规模 stress（25x8MiB=200MiB），不替代默认 400MiB 判定")
    parser.add_argument("--timing-attempts", type=int, default=3)
    parser.add_argument("--stress-files", type=int, default=20)
    parser.add_argument("--stress-mib-per-file", type=float, default=20.0)
    args = parser.parse_args()

    work_root = Path(args.work_dir)
    if not work_root.is_absolute():
        work_root = REPO_ROOT / work_root
    work_root.mkdir(parents=True, exist_ok=True)

    rec = Recorder()
    report: Dict[str, Any] = {
        "schema": "calbatch-acceptance-report/v1",
        "repo_root": str(REPO_ROOT),
        "python": sys.version.split()[0],
        "argv": sys.argv[1:],
        "checks": rec.checks,
        "metrics": {},
        "failures": [],
        "passed": False,
    }

    try:
        binary = ensure_build_and_tests(args, rec)
        report["metrics"]["edge"] = verify_edge(rec, binary, work_root)
        if not args.edge_only:
            report["metrics"]["stress"] = verify_stress(rec, binary, work_root, args)
    except (AcceptanceError, subprocess.TimeoutExpired, json.JSONDecodeError,
            KeyError, OSError) as error:
        rec.failures.append(f"验收执行异常: {type(error).__name__}: {error}")
        print(f"\n[FATAL] {type(error).__name__}: {error}", file=sys.stderr)

    report["checks"] = rec.checks
    report["failures"] = rec.failures
    report["passed"] = not rec.failures
    report_path = work_root / "acceptance-report.json"
    report_path.write_text(
        json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )

    total = len(rec.checks)
    passed = total - len(rec.failures)
    print("\n========== 验收汇总 ==========")
    print(f"检查项 {passed}/{total} 通过；失败 {len(rec.failures)} 个")
    for failure in rec.failures:
        print(f"  - {failure}")
    print(f"详细报告: {report_path}")
    print("ACCEPTANCE " + ("PASS" if report["passed"] else "FAIL"))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
