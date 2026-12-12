#!/usr/bin/env python3
"""CAL64 归档工程的自包含语料生成器（仅 Python 标准库）。

生成与 include/calbatch/format.hpp 完全一致的定长 64 B 小端记录流：

    struct CAL6Record {
        char     magic[4];          // 0..3   "CAL6"
        uint32_t station_id;        // 4..7
        uint32_t batch_id;         // 8..11
        uint32_t sequence;          // 12..15
        uint16_t flags;             // 16..17
        uint16_t sample_count;     // 18..19 固定 5
        uint32_t quality;           // 20..23
        double   measurements[5];   // 24..63 IEEE-754 LE
    };

三种剖面：
  tiny  : CTest smoke 使用的最小交错/跨文件/零扇区/尾部语料
  edge  : 功能与差异归因矩阵（6 个文件，覆盖全部异常类别与处置码）
  stress: 规格规模性能语料（默认 20 文件 × 20 MiB = 400 MiB，25 个站批键轮询交错）

每个剖面同时写出 ledger.tsv（实验室登记清单）与 truth.json（独立事实基准）。
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

MAGIC = b"CAL6"
RECORD_SIZE = 64
MEASUREMENT_OFFSET = 24
RECORD_STRUCT = struct.Struct("<4sIIIHHI5d")

assert RECORD_STRUCT.size == RECORD_SIZE, RECORD_STRUCT.size


def pack_record(
    station_id: int,
    batch_id: int,
    sequence: int,
    measurements: List[float],
    flags: int = 0,
    sample_count: int = 5,
    quality: int = 0,
    magic: bytes = MAGIC,
) -> bytes:
    if len(measurements) != 5:
        raise ValueError("CAL6 记录必须包含 5 个测量值")
    return RECORD_STRUCT.pack(
        magic,
        station_id & 0xFFFFFFFF,
        batch_id & 0xFFFFFFFF,
        sequence & 0xFFFFFFFF,
        flags & 0xFFFF,
        sample_count & 0xFFFF,
        quality & 0xFFFFFFFF,
        float(measurements[0]),
        float(measurements[1]),
        float(measurements[2]),
        float(measurements[3]),
        float(measurements[4]),
    )


def good_values(sequence: int, salt: int = 0) -> List[float]:
    """所有分量稳定落在 [5, 86) 内，保证通过 [0,100] 登记限值。"""
    return [
        round(5.0 + ((sequence * 7 + j * 13 + salt * 3) % 80) + j * 0.25, 4)
        for j in range(5)
    ]


HOT_VALUES = [10.0, 20.0, 150.0, 30.0, 40.0]
COLD_VALUES = [10.0, 20.0, -5.0, 30.0, 40.0]
ZERO_VALUES = [0.0, 0.0, 0.0, 0.0, 0.0]


class FileBuilder:
    def __init__(self, path: Path):
        self.path = path
        self.parts: List[bytes] = []
        self.size = 0
        self._handle = None
        self._streamed = False

    def append_bytes(self, data: bytes) -> int:
        offset = self.size
        if data:
            self.parts.append(data)
            self.size += len(data)
        return offset

    def append_record(self, *args, **kwargs) -> int:
        data = pack_record(*args, **kwargs)
        if len(data) != RECORD_SIZE:
            raise AssertionError("记录长度必须为 64 B")
        return self.append_bytes(data)

    def begin_stream(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self._handle = self.path.open("wb")
        self._streamed = True
        return self._handle

    def write_stream(self, data: bytes) -> None:
        if self._handle is None:
            raise RuntimeError("FileBuilder 未 begin_stream")
        self._handle.write(data)
        self.size += len(data)

    def close_stream(self) -> None:
        if self._handle is not None:
            self._handle.close()
            self._handle = None

    def write(self) -> None:
        if self._handle is not None:
            self.close_stream()
        if self._streamed:
            return
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with self.path.open("wb") as handle:
            for part in self.parts:
                handle.write(part)


class TruthModel:
    """记录生成过程中注入的事实，供验收脚本独立比对。"""

    def __init__(self) -> None:
        self.batch_stats: Dict[Tuple[int, int], Dict[str, int]] = {}
        self.key_files: Dict[Tuple[int, int], set] = {}
        self.classifications: List[dict] = []
        self.files: List[dict] = []

    def _batch(self, key: Tuple[int, int]) -> Dict[str, int]:
        if key not in self.batch_stats:
            self.batch_stats[key] = {
                "accepted": 0,
                "over_limit": 0,
                "zero_sectors": 0,
                "tail_fragments": 0,
                "malformed": 0,
                "complete_blocks": 0,
            }
        return self.batch_stats[key]

    def note_block(self, key: Tuple[int, int], file_index: int) -> None:
        self._batch(key)["complete_blocks"] += 1
        self.key_files.setdefault(key, set()).add(file_index)

    def note_good(self, key: Tuple[int, int], file_index: int, over_limit: bool) -> None:
        stats = self._batch(key)
        stats["accepted"] += 1
        stats["complete_blocks"] += 1
        if over_limit:
            stats["over_limit"] += 1
        self.key_files.setdefault(key, set()).add(file_index)

    def note_zero(self, key: Tuple[int, int], file_index: int, start: int, end: int) -> None:
        stats = self._batch(key)
        stats["zero_sectors"] += 1
        stats["complete_blocks"] += 1
        self.key_files.setdefault(key, set()).add(file_index)
        self.classifications.append(
            {
                "category": "ZERO_MEASUREMENT_SECTOR",
                "admissible": False,
                "file_index": file_index,
                "start_offset": start,
                "end_offset": end,
                "length": end - start,
                "has_station": True,
                "has_batch": True,
                "station_id": key[0],
                "batch_id": key[1],
            }
        )

    def note_malformed(
        self, key: Tuple[int, int], file_index: int, start: int, end: int, detail: str
    ) -> None:
        stats = self._batch(key)
        stats["malformed"] += 1
        stats["complete_blocks"] += 1
        self.key_files.setdefault(key, set()).add(file_index)
        self.classifications.append(
            {
                "category": "MALFORMED_RECORD",
                "admissible": False,
                "file_index": file_index,
                "start_offset": start,
                "end_offset": end,
                "length": end - start,
                "has_station": True,
                "has_batch": True,
                "station_id": key[0],
                "batch_id": key[1],
                "detail": detail,
            }
        )

    def note_tail(
        self,
        file_index: int,
        start: int,
        length: int,
        station_id: Optional[int],
        batch_id: Optional[int],
    ) -> None:
        has_station = station_id is not None
        has_batch = batch_id is not None
        if has_batch:
            key = (station_id, batch_id)  # type: ignore[arg-type]
            stats = self._batch(key)
            stats["tail_fragments"] += 1
            self.key_files.setdefault(key, set()).add(file_index)
        self.classifications.append(
            {
                "category": "TRUNCATED_TAIL_RECORD",
                "admissible": False,
                "file_index": file_index,
                "start_offset": start,
                "end_offset": start + length,
                "length": length,
                "has_station": has_station,
                "has_batch": has_batch,
                "station_id": station_id if has_station else 0,
                "batch_id": batch_id if has_batch else 0,
            }
        )

    def totals(self) -> dict:
        return {
            "accepted": sum(s["accepted"] for s in self.batch_stats.values()),
            "zero_sectors": sum(s["zero_sectors"] for s in self.batch_stats.values()),
            "tail_fragments": len(
                [c for c in self.classifications if c["category"] == "TRUNCATED_TAIL_RECORD"]
            ),
            "malformed_records": sum(s["malformed"] for s in self.batch_stats.values()),
            "complete_blocks": sum(s["complete_blocks"] for s in self.batch_stats.values()),
        }


def write_ledger(path: Path, rows: List[dict]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        "station_id\tbatch_id\texpected_records\texpected_over_limit\t"
        "lower_limit\tupper_limit"
    ]
    for row in sorted(rows, key=lambda r: (r["station_id"], r["batch_id"])):
        lines.append(
            f"{row['station_id']}\t{row['batch_id']}\t{row['expected_records']}\t"
            f"{row['expected_over_limit']}\t{row['lower_limit']:.1f}\t{row['upper_limit']:.1f}"
        )
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def reset_data_dir(work: Path) -> Path:
    """每次生成前清理 data 目录中的旧 .bin，避免不同规模剖面复用目录时残留文件。"""
    data = work / "data"
    data.mkdir(parents=True, exist_ok=True)
    for stale in data.glob("*.bin"):
        stale.unlink()
    return data


def finalize_truth(
    work: Path,
    profile: str,
    model: TruthModel,
    builders: List[FileBuilder],
    ledger_rows: List[dict],
    station_actions: Dict[int, str],
    expected_differences: List[dict],
    extra: Optional[dict] = None,
) -> None:
    file_meta = []
    for index, builder in enumerate(builders):
        builder.write()
        file_meta.append(
            {
                "index": index,
                "name": builder.path.name,
                "path": str(builder.path),
                "bytes": builder.size,
            }
        )
        model.files.append(file_meta[-1])

    ledger_keys = {(r["station_id"], r["batch_id"]): r for r in ledger_rows}
    station_expected: Dict[str, dict] = {}
    all_station_ids = set(station_actions)
    for (sid, bid), stats in model.batch_stats.items():
        all_station_ids.add(sid)
        station_expected.setdefault(str(sid), {"batches": {}})
        ledger_row = ledger_keys.get((sid, bid))
        station_expected[str(sid)]["batches"][str(bid)] = {
            "accepted": stats["accepted"],
            "over_limit_observed": stats["over_limit"],
            "zero_sectors": stats["zero_sectors"],
            "tail_fragments": stats["tail_fragments"],
            "malformed": stats["malformed"],
            "complete_blocks": stats["complete_blocks"],
            "in_ledger": ledger_row is not None,
            "expected_records": ledger_row["expected_records"] if ledger_row else 0,
            "expected_over_limit": ledger_row["expected_over_limit"] if ledger_row else 0,
            "cross_file": len(model.key_files.get((sid, bid), set())) >= 2,
            "source_file_indexes": sorted(model.key_files.get((sid, bid), set())),
        }

    for sid in sorted(all_station_ids):
        entry = station_expected.setdefault(str(sid), {"batches": {}})
        ledger_total = sum(
            r["expected_records"] for r in ledger_rows if r["station_id"] == sid
        )
        observed_total = sum(
            b["accepted"] for b in entry["batches"].values()
        )
        entry["ledger_expected_records"] = ledger_total
        entry["expected_accepted_records"] = observed_total
        entry["count_match_design"] = ledger_total == observed_total
        entry["station_action"] = station_actions.get(sid, "ALL_MATCH")

    # 把仅存在于登记清单、文件中完全没有记录的站批也补进事实，
    # 使验收可以逐批核对 MISSING_BATCH 这类零观测行。
    for row in ledger_rows:
        sid = row["station_id"]
        bid = row["batch_id"]
        entry = station_expected.setdefault(str(sid), {"batches": {}})
        batch_entry = entry["batches"].setdefault(
            str(bid),
            {
                "accepted": 0,
                "over_limit_observed": 0,
                "zero_sectors": 0,
                "tail_fragments": 0,
                "malformed": 0,
                "complete_blocks": 0,
                "in_ledger": True,
                "expected_records": row["expected_records"],
                "expected_over_limit": row["expected_over_limit"],
                "cross_file": False,
                "source_file_indexes": [],
            },
        )
        batch_entry["in_ledger"] = True
        batch_entry["expected_records"] = row["expected_records"]
        batch_entry["expected_over_limit"] = row["expected_over_limit"]

    for classification in model.classifications:
        classification["file_name"] = file_meta[classification["file_index"]]["name"]

    truth = {
        "schema": "calbatch-corpus-truth/v1",
        "profile": profile,
        "format": "CAL64-RECORD-V1",
        "record_size": RECORD_SIZE,
        "files": file_meta,
        "ledger": sorted(ledger_rows, key=lambda r: (r["station_id"], r["batch_id"])),
        "stations": station_expected,
        "classifications": model.classifications,
        "expected_differences": expected_differences,
        "totals": model.totals(),
        "cross_file_batches": sorted(
            [
                {"station_id": k[0], "batch_id": k[1]}
                for k, files in model.key_files.items()
                if len(files) >= 2
            ],
            key=lambda x: (x["station_id"], x["batch_id"]),
        ),
    }
    if extra:
        truth.update(extra)
    (work / "truth.json").write_text(
        json.dumps(truth, ensure_ascii=False, indent=2, sort_keys=False) + "\n",
        encoding="utf-8",
    )


def build_tiny(work: Path) -> None:
    data = reset_data_dir(work)
    builders = [FileBuilder(data / "tiny_00.bin"), FileBuilder(data / "tiny_01.bin")]
    model = TruthModel()

    s1, b1 = 7001, 8001
    s2, b2 = 7002, 8002

    off = builders[0].append_record(s1, b1, 1, good_values(1))
    model.note_good((s1, b1), 0, False)
    off = builders[0].append_record(s2, b2, 1, good_values(1))
    model.note_good((s2, b2), 0, False)
    builders[0].append_record(s1, b1, 2, good_values(2))
    model.note_good((s1, b1), 0, False)
    zoff = builders[0].append_record(s1, b1, 901, ZERO_VALUES)
    model.note_zero((s1, b1), 0, zoff, zoff + RECORD_SIZE)

    builders[1].append_record(s1, b1, 3, good_values(3))
    model.note_good((s1, b1), 1, False)
    builders[1].append_record(s2, b2, 2, good_values(2))
    model.note_good((s2, b2), 1, False)
    builders[1].append_record(s1, b1, 4, good_values(4))
    model.note_good((s1, b1), 1, False)

    tail_full = pack_record(s2, b2, 5, good_values(5))
    tail_len = 18
    tail_start = builders[1].append_bytes(tail_full[:tail_len])
    model.note_tail(1, tail_start, tail_len, s2, b2)

    ledger_rows = [
        {"station_id": s1, "batch_id": b1, "expected_records": 4,
         "expected_over_limit": 0, "lower_limit": 0.0, "upper_limit": 100.0},
        {"station_id": s2, "batch_id": b2, "expected_records": 2,
         "expected_over_limit": 0, "lower_limit": 0.0, "upper_limit": 100.0},
    ]
    write_ledger(work / "ledger.tsv", ledger_rows)
    finalize_truth(
        work,
        "tiny",
        model,
        builders,
        ledger_rows,
        {s1: "ALL_MATCH", s2: "ALL_MATCH"},
        [],
    )


def build_edge(work: Path, seed: int) -> None:
    data = reset_data_dir(work)
    rng = __import__("random").Random(seed)
    builders = [FileBuilder(data / f"edge_{i:02d}.bin") for i in range(6)]
    model = TruthModel()

    S_CLEAN_A, B_CLEAN_A1 = 3101, 4101
    B_CLEAN_A2 = 4102
    S_CLEAN_B, B_CLEAN_B = 3102, 4201
    S_TAIL, B_TAIL = 3201, 4301
    S_MISSING, B_MISSING = 3301, 4401
    S_OVER, B_OVER = 3401, 4501
    S_UNREG, B_UNREG = 3501, 4601
    S_SHORT, B_SHORT = 3601, 4701

    def good(fi: int, sid: int, bid: int, seq: int, salt: int = 0,
             values: Optional[List[float]] = None) -> None:
        builders[fi].append_record(
            sid, bid, seq, values if values is not None else good_values(seq, salt)
        )
        model.note_good((sid, bid), fi, over_limit=values in (HOT_VALUES, COLD_VALUES))

    def zero(fi: int, sid: int, bid: int, seq: int) -> None:
        start = builders[fi].append_record(sid, bid, seq, ZERO_VALUES)
        model.note_zero((sid, bid), fi, start, start + RECORD_SIZE)

    # ---- edge_00.bin：两站交错开局，并引入短缺点站 ----
    good(0, S_CLEAN_A, B_CLEAN_A1, 1)
    good(0, S_CLEAN_B, B_CLEAN_B, 1)
    good(0, S_CLEAN_A, B_CLEAN_A1, 2)
    good(0, S_CLEAN_B, B_CLEAN_B, 2)
    good(0, S_SHORT, B_SHORT, 1)
    good(0, S_TAIL, B_TAIL, 3)
    good(0, S_CLEAN_A, B_CLEAN_A1, 3)
    good(0, S_CLEAN_B, B_CLEAN_B, 3)
    zero(0, S_CLEAN_A, B_CLEAN_A1, 901)

    # ---- edge_01.bin：延续批次继续交错；尾部差异站 + 可归属半条 ----
    good(1, S_CLEAN_A, B_CLEAN_A1, 4)
    good(1, S_CLEAN_B, B_CLEAN_B, 4)
    good(1, S_TAIL, B_TAIL, 1)
    good(1, S_CLEAN_A, B_CLEAN_A1, 5)
    good(1, S_CLEAN_B, B_CLEAN_B, 5)
    good(1, S_TAIL, B_TAIL, 2)
    good(1, S_TAIL, B_TAIL, 4)
    good(1, S_CLEAN_A, B_CLEAN_A1, 6)
    good(1, S_CLEAN_B, B_CLEAN_B, 6)
    good(1, S_TAIL, B_TAIL, 5)
    good(1, S_TAIL, B_TAIL, 6)
    good(1, S_TAIL, B_TAIL, 7)
    zero(1, S_TAIL, B_TAIL, 902)
    tail_record = pack_record(S_TAIL, B_TAIL, 8, good_values(8))
    tail_len = 33
    tail_start = builders[1].append_bytes(tail_record[:tail_len])
    model.note_tail(1, tail_start, tail_len, S_TAIL, B_TAIL)

    # ---- edge_02.bin：超限站两条越界值之一在此；短缺点站延续 ----
    good(2, S_CLEAN_A, B_CLEAN_A1, 7)
    good(2, S_CLEAN_B, B_CLEAN_B, 7)
    good(2, S_OVER, B_OVER, 1)
    good(2, S_CLEAN_A, B_CLEAN_A1, 8)
    good(2, S_CLEAN_B, B_CLEAN_B, 8)
    good(2, S_OVER, B_OVER, 2, values=HOT_VALUES)
    good(2, S_CLEAN_A, B_CLEAN_A1, 9)
    good(2, S_CLEAN_B, B_CLEAN_B, 9)
    good(2, S_OVER, B_OVER, 3)
    zero(2, S_OVER, B_OVER, 903)
    good(2, S_SHORT, B_SHORT, 2)
    good(2, S_CLEAN_A, B_CLEAN_A1, 10)

    # ---- edge_03.bin：未登记站批出现；短缺点站继续 ----
    good(3, S_CLEAN_A, B_CLEAN_A1, 11)
    good(3, S_UNREG, B_UNREG, 1)
    good(3, S_CLEAN_A, B_CLEAN_A1, 12)
    good(3, S_UNREG, B_UNREG, 2)
    good(3, S_SHORT, B_SHORT, 3)
    good(3, S_UNREG, B_UNREG, 3)
    good(3, S_SHORT, B_SHORT, 4)
    good(3, S_UNREG, B_UNREG, 4)

    # ---- edge_04.bin：干净站第二个批次；超限站补足 5 条（第二条越界） ----
    good(4, S_CLEAN_A, B_CLEAN_A2, 1)
    good(4, S_SHORT, B_SHORT, 5)
    good(4, S_CLEAN_A, B_CLEAN_A2, 2)
    good(4, S_SHORT, B_SHORT, 6)
    good(4, S_CLEAN_A, B_CLEAN_A2, 3)
    good(4, S_CLEAN_A, B_CLEAN_A2, 4)
    good(4, S_OVER, B_OVER, 4)
    good(4, S_OVER, B_OVER, 5, values=COLD_VALUES)

    # ---- edge_05.bin：坏 magic 完整块（复用已登记超限键，隔离不计数）
    #      + 文件末尾 6 字节不可识别短尾 ----
    malformed = bytearray(pack_record(S_OVER, B_OVER, 77, good_values(77)))
    malformed[0:4] = b"NOPE"
    malformed_start = builders[5].append_bytes(bytes(malformed))
    model.note_malformed(
        (S_OVER, B_OVER), 5, malformed_start, malformed_start + RECORD_SIZE,
        "bad CAL6 magic or unsupported sample count",
    )
    garbage_tail = bytes([0x00, 0x01, 0x02, 0x03, 0x04, 0x05])
    garbage_start = builders[5].append_bytes(garbage_tail)
    model.note_tail(5, garbage_start, len(garbage_tail), None, None)

    ledger_rows = [
        {"station_id": S_CLEAN_A, "batch_id": B_CLEAN_A1, "expected_records": 12,
         "expected_over_limit": 0, "lower_limit": 0.0, "upper_limit": 100.0},
        {"station_id": S_CLEAN_A, "batch_id": B_CLEAN_A2, "expected_records": 4,
         "expected_over_limit": 0, "lower_limit": 0.0, "upper_limit": 100.0},
        {"station_id": S_CLEAN_B, "batch_id": B_CLEAN_B, "expected_records": 9,
         "expected_over_limit": 0, "lower_limit": 0.0, "upper_limit": 100.0},
        {"station_id": S_TAIL, "batch_id": B_TAIL, "expected_records": 8,
         "expected_over_limit": 0, "lower_limit": 0.0, "upper_limit": 100.0},
        {"station_id": S_MISSING, "batch_id": B_MISSING, "expected_records": 6,
         "expected_over_limit": 0, "lower_limit": 0.0, "upper_limit": 100.0},
        {"station_id": S_OVER, "batch_id": B_OVER, "expected_records": 5,
         "expected_over_limit": 1, "lower_limit": 0.0, "upper_limit": 100.0},
        {"station_id": S_SHORT, "batch_id": B_SHORT, "expected_records": 10,
         "expected_over_limit": 0, "lower_limit": 0.0, "upper_limit": 100.0},
    ]
    write_ledger(work / "ledger.tsv", ledger_rows)

    station_actions = {
        S_CLEAN_A: "ALL_MATCH",
        S_CLEAN_B: "ALL_MATCH",
        S_TAIL: "REPAIR_FILE_TAIL_ONLY",
        S_MISSING: "REQUEST_FULL_BATCH_RETRANSMISSION",
        S_OVER: "RECONCILE_REGISTRATION",
        S_UNREG: "REQUEST_FULL_BATCH_RETRANSMISSION",
        S_SHORT: "REQUEST_FULL_BATCH_RETRANSMISSION",
    }
    expected_differences = [
        {"station_id": S_TAIL, "batch_id": B_TAIL,
         "issue_type": "TAIL_TRUNCATION_COUNT_MISMATCH",
         "action_code": "REPAIR_FILE_TAIL_ONLY",
         "expected_records": 8, "observed_records": 7, "record_delta": -1,
         "expected_over_limit": 0, "observed_over_limit": 0, "over_limit_delta": 0},
        {"station_id": S_MISSING, "batch_id": B_MISSING,
         "issue_type": "MISSING_BATCH",
         "action_code": "REQUEST_FULL_BATCH_RETRANSMISSION",
         "expected_records": 6, "observed_records": 0, "record_delta": -6,
         "expected_over_limit": 0, "observed_over_limit": 0, "over_limit_delta": 0},
        {"station_id": S_OVER, "batch_id": B_OVER,
         "issue_type": "OVERLIMIT_COUNT_MISMATCH",
         "action_code": "RECHECK_LIMITS_AND_RESEND_BATCH",
         "expected_records": 5, "observed_records": 5, "record_delta": 0,
         "expected_over_limit": 1, "observed_over_limit": 2, "over_limit_delta": 1},
        {"station_id": S_UNREG, "batch_id": B_UNREG,
         "issue_type": "UNREGISTERED_BATCH",
         "action_code": "REQUEST_REGISTRATION_OR_FULL_UPLOAD",
         "expected_records": 0, "observed_records": 4, "record_delta": 4,
         "expected_over_limit": 0, "observed_over_limit": 0, "over_limit_delta": 0},
        {"station_id": S_SHORT, "batch_id": B_SHORT,
         "issue_type": "RECORD_COUNT_SHORTAGE",
         "action_code": "REQUEST_FULL_BATCH_RETRANSMISSION",
         "expected_records": 10, "observed_records": 6, "record_delta": -4,
         "expected_over_limit": 0, "observed_over_limit": 0, "over_limit_delta": 0},
    ]
    finalize_truth(
        work, "edge", model, builders, ledger_rows, station_actions,
        expected_differences, extra={"seed": seed, "rng_used": rng is not None},
    )


def build_stress(work: Path, files: int, mib_per_file: float) -> None:
    if files < 12 or files > 40:
        raise ValueError("stress 剖面要求 12..40 个批文件")
    bytes_per_file = int(round(mib_per_file * 1024 * 1024))
    if bytes_per_file % RECORD_SIZE != 0:
        raise ValueError("单文件字节数必须是 64 的整数倍")
    records_per_file = bytes_per_file // RECORD_SIZE

    station_count = 5
    batches_per_station = 5
    key_count = station_count * batches_per_station
    total_records = files * records_per_file
    if total_records % key_count != 0:
        raise ValueError("记录总数必须能被站批键数整除，以便清单精确对账")
    records_per_key = total_records // key_count

    data = reset_data_dir(work)
    builders = [
        FileBuilder(data / f"stress_{index:02d}.bin") for index in range(files)
    ]
    model = TruthModel()

    chunk_records = 50_000
    global_seq = 0
    for file_index, builder in enumerate(builders):
        handle = builder.begin_stream()
        try:
            written_in_file = 0
            while written_in_file < records_per_file:
                batch_bytes = bytearray()
                count = min(chunk_records, records_per_file - written_in_file)
                for _ in range(count):
                    key_index = global_seq % key_count
                    station_id = 5000 + key_index // batches_per_station
                    batch_id = 6000 + key_index % batches_per_station
                    batch_bytes.extend(
                        pack_record(
                            station_id,
                            batch_id,
                            global_seq & 0xFFFFFFFF,
                            good_values(global_seq % 1000, salt=file_index),
                        )
                    )
                    model.note_good((station_id, batch_id), file_index, False)
                    global_seq += 1
                    written_in_file += 1
                builder.write_stream(batch_bytes)
        finally:
            builder.close_stream()

    ledger_rows = []
    for station_index in range(station_count):
        for batch_index in range(batches_per_station):
            ledger_rows.append(
                {
                    "station_id": 5000 + station_index,
                    "batch_id": 6000 + batch_index,
                    "expected_records": records_per_key,
                    "expected_over_limit": 0,
                    "lower_limit": 0.0,
                    "upper_limit": 100.0,
                }
            )
    write_ledger(work / "ledger.tsv", ledger_rows)
    station_actions = {5000 + i: "ALL_MATCH" for i in range(station_count)}
    finalize_truth(
        work,
        "stress",
        model,
        builders,
        ledger_rows,
        station_actions,
        [],
        extra={
            "stress_files": files,
            "mib_per_file": mib_per_file,
            "records_per_file": records_per_file,
            "records_per_key": records_per_key,
            "total_records": total_records,
        },
    )


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="生成 CAL64 归档测试语料")
    parser.add_argument("--profile", choices=["tiny", "edge", "stress"], required=True)
    parser.add_argument("--work-dir", required=True)
    parser.add_argument("--seed", type=int, default=20261212)
    parser.add_argument("--stress-files", type=int, default=20)
    parser.add_argument("--stress-mib-per-file", type=float, default=20.0)
    args = parser.parse_args(argv)

    work = Path(args.work_dir).resolve()
    work.mkdir(parents=True, exist_ok=True)

    if args.profile == "tiny":
        build_tiny(work)
    elif args.profile == "edge":
        build_edge(work, args.seed)
    else:
        build_stress(work, args.stress_files, args.stress_mib_per_file)

    truth_path = work / "truth.json"
    truth = json.loads(truth_path.read_text(encoding="utf-8"))
    print(
        json.dumps(
            {
                "generator": "tools/generate_corpus.py",
                "profile": args.profile,
                "work_dir": str(work),
                "data_dir": str(work / "data"),
                "ledger": str(work / "ledger.tsv"),
                "truth": str(truth_path),
                "files": len(truth["files"]),
                "input_bytes": sum(f["bytes"] for f in truth["files"]),
                "totals": truth["totals"],
            },
            ensure_ascii=False,
        )
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
