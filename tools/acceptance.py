#!/usr/bin/env python3
"""Independent acceptance harness for the acoustic segment retention chain.

The verifier re-parses the raw segment stream, the independent archive file,
the generator manifest (when present), ``retention.tsv`` and
``decisions.tsv``.  It recomputes every business gate from those inputs and
drives the ``query`` CLI itself.  ``metrics.json`` is used only for the
component-instrumented P95 and as a cross-check; pass/fail decisions for the
business requirements are made by this script.

Examples
--------
python3 tools/acceptance.py all
python3 tools/acceptance.py all --seeds 11,2024 --lengths 20000,300000
python3 tools/acceptance.py verify-one \
    --dataset /tmp/ac-data-20k-v2 --run work/acceptance/runs/n20000-s11
"""

from __future__ import annotations

import argparse
import csv
import io
import json
import math
import os
import platform
import re
import shutil
import subprocess
import sys
import time
import traceback
from collections import Counter, defaultdict
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Optional

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BINARY = REPO_ROOT / "build" / "acoustic_archive"
REPORT_NAME = "acceptance-report.json"
WINDOW_SECONDS = 1800.0
BIN_COUNT = 8
CAPACITY_LIMIT = 4000
TIME_EPS = 1e-6
PP_EPS = 1e-9

ANOMALY_KEYWORDS = (
    "异常", "冲击", "故障", "报警", "告警",
    "anomal", "impact", "shock", "fault", "alarm",
)
BOUNDARY_CODES = (
    "D_DUPLICATE_ID",
    "E_UNKNOWN_STATE",
    "W_DURATION_ZERO",
    "W_DURATION_MISSING",
    "W_OUT_OF_ORDER_TIME",
    "E_MALFORMED_LINE",
)
REQUIRED_ARTIFACTS = [
    "retention.tsv", "retention.txt", "decisions.tsv", "composition.csv",
    "drift.csv", "drift_trace.tsv", "periods.csv", "anomaly.csv",
    "query_results.tsv", "metrics.json", "run_report.txt",
]


# ---------------------------------------------------------------------------
# Independent parsing (mirrors the documented wire formats)
# ---------------------------------------------------------------------------

def parse_number(text: Any) -> Optional[float]:
    if text is None:
        return None
    token = str(text).strip()
    if not token or token in {
        "NA", "N/A", "NaN", "nan", "NAN", "-", "--", "null", "NULL", "缺失",
    }:
        return None
    if token.endswith("%"):
        token = token[:-1].strip()
    try:
        value = float(token)
    except ValueError:
        return None
    if not math.isfinite(value):
        return None
    return value


def split_fields(line: str) -> list[str]:
    if "," in line:
        return [part.strip() for part in line.split(",")]
    return line.split()


def is_header_line(line: str, fields: list[str]) -> bool:
    if "片段编号" in line or "segment_id" in line.lower() or (
        "segment id" in line.lower()
    ):
        return True
    if fields:
        first = fields[0].strip().lower()
        if first in {"id", "segment_id", "segmentid", "segment", "片段编号", "编号"}:
            return True
    return False


def parse_duration_token(token: str) -> tuple[bool, bool, float]:
    """Return (ok, missing, seconds), matching the component normalization."""
    text = (token or "").strip()
    if text == "" or text in {
        "NA", "N/A", "NaN", "-", "--", "null", "NULL", "缺失",
    }:
        return True, True, 0.0
    low = text.lower()
    scale = 1.0
    if "ms" in low or "毫秒" in text:
        scale = 1.0 / 1000.0
    elif "us" in low or "µs" in low or "微秒" in text:
        scale = 1.0 / 1_000_000.0
    elif "min" in low or "分钟" in text:
        scale = 60.0
    elif "s" in low or "秒" in text:
        scale = 1.0
    numeric_text = re.sub(
        r"(毫秒|微秒|分钟|秒|ms|us|µs|min|s)$",
        "", text, flags=re.IGNORECASE,
    ).strip()
    value = parse_number(numeric_text)
    if value is None:
        return False, False, 0.0
    return True, False, value * scale


def parse_time_token(token: str) -> Optional[float]:
    text = (token or "").strip()
    if not text:
        return None
    numeric = parse_number(text)
    if numeric is not None:
        if numeric > 1.0e14:
            return numeric / 1.0e6
        if numeric > 1.0e11:
            return numeric / 1.0e3
        return numeric
    iso_text = text.replace("T", " ")
    if iso_text.endswith("Z"):
        iso_text = iso_text[:-1] + "+00:00"
    try:
        parsed = datetime.fromisoformat(iso_text)
    except ValueError:
        return None
    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=timezone.utc)
    return parsed.timestamp()


@dataclass
class Archive:
    labels: list[str]
    shares: list[float]

    @property
    def index(self) -> dict[str, int]:
        return {label: i for i, label in enumerate(self.labels)}


def load_archive(path: Path) -> Archive:
    labels: list[str] = []
    shares: list[float] = []
    position: dict[str, int] = {}
    for raw in Path(path).read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.rstrip("\r")
        trimmed = line.strip()
        if not trimmed or trimmed.startswith("#"):
            continue
        fields = split_fields(line)
        if len(fields) == 1 and "=" in fields[0]:
            key, _, value = fields[0].partition("=")
            fields = [key.strip(), value.strip()]
        label = ""
        numbers: list[float] = []
        for field in fields:
            number = parse_number(field)
            if number is not None:
                numbers.append(number)
            elif not label and field.strip():
                label = field.strip()
        if not label or not numbers:
            continue
        share: Optional[float] = None
        for number in numbers:
            if 0.0 <= number <= 1.000001:
                share = number
                break
        if share is None:
            share = numbers[-1]
            if share > 1.5:
                share /= 100.0
        elif share > 1.0:
            share = 1.0
        if label in position:
            shares[position[label]] += share
        else:
            position[label] = len(labels)
            labels.append(label)
            shares.append(share)
    if not labels:
        raise ValueError(f"archive has no state rows: {path}")
    total = sum(shares)
    if total > 1.5 or (total > 0.0 and abs(total - 1.0) > 0.02):
        shares = [value / total for value in shares]
    return Archive(labels=labels, shares=shares)


@dataclass
class Record:
    line: int
    id: str
    device: str
    state: str
    duration: float
    time: float
    missing_duration: bool = False
    zero_duration: bool = False
    out_of_order: bool = False
    time_token: str = ""
    duration_token: str = ""


@dataclass
class LineInfo:
    line: int
    raw: str
    fields: list[str]
    status: str
    record: Optional[Record] = None


@dataclass
class Stream:
    path: Path
    total_lines: int
    line_infos: list[LineInfo]
    records: list[Record]
    by_id: dict[str, Record]
    status_counts: Counter


def parse_segment_stream(path: Path, known_states: set[str]) -> Stream:
    text = Path(path).read_text(encoding="utf-8", errors="replace")
    physical_lines = text.splitlines()
    line_infos: list[LineInfo] = []
    records: list[Record] = []
    by_id: dict[str, Record] = {}
    seen_ids: set[str] = set()
    status_counts = Counter()
    maximum_time = -math.inf

    for line_number, raw_line in enumerate(physical_lines, start=1):
        line = raw_line.rstrip("\r")
        fields = split_fields(line)
        info = LineInfo(line=line_number, raw=line, fields=fields,
                        status="malformed")
        line_infos.append(info)

        if is_header_line(line, fields):
            info.status = "header"
            status_counts["header"] += 1
            continue
        if len(fields) < 4:
            status_counts["malformed"] += 1
            continue

        if len(fields) >= 5:
            segment_id, device, state = fields[0], fields[1], fields[2]
            duration_token, time_token = fields[3], fields[4]
        else:
            segment_id, device, state, time_token = (
                fields[0], fields[1], fields[2], fields[3],
            )
            duration_token = ""

        if not segment_id or not device or not state:
            status_counts["malformed"] += 1
            continue
        event_time = parse_time_token(time_token)
        if event_time is None:
            status_counts["malformed"] += 1
            continue
        duration_ok, missing_duration, duration_value = parse_duration_token(
            duration_token
        )
        duration = duration_value if duration_ok else 0.0

        record = Record(
            line=line_number,
            id=segment_id,
            device=device,
            state=state,
            duration=duration,
            time=event_time,
            missing_duration=missing_duration,
            zero_duration=(duration == 0.0),
            time_token=time_token,
            duration_token=duration_token,
        )
        info.record = record

        if segment_id in seen_ids:
            info.status = "duplicate"
            status_counts["duplicate"] += 1
            continue
        seen_ids.add(segment_id)

        if state not in known_states:
            info.status = "unknown"
            status_counts["unknown"] += 1
            continue

        if event_time < maximum_time - TIME_EPS:
            record.out_of_order = True
        else:
            maximum_time = event_time
        info.status = "valid"
        status_counts["valid"] += 1
        records.append(record)
        by_id[segment_id] = record

    return Stream(
        path=Path(path),
        total_lines=len(physical_lines),
        line_infos=line_infos,
        records=records,
        by_id=by_id,
        status_counts=status_counts,
    )


def is_anomaly_state(label: str, explicit: Optional[list[str]] = None) -> bool:
    for explicit_label in explicit or []:
        if label == explicit_label or label.lower() == explicit_label.lower():
            return True
    lowered = label.lower()
    return any(
        (keyword in lowered) if keyword.isascii() else (keyword in label)
        for keyword in ANOMALY_KEYWORDS
    )


def bin_for_line(line_number: int, total_lines: int,
                 bin_count: int = BIN_COUNT) -> int:
    total = max(1, total_lines)
    return min(bin_count - 1, ((line_number - 1) * bin_count) // total)


def load_retention_rows(path: Path) -> list[dict[str, str]]:
    if not Path(path).exists():
        return []
    with Path(path).open("r", encoding="utf-8", newline="") as handle:
        return list(csv.DictReader(handle, delimiter="\t"))


def answer_retention(records: list[Record], device: str, start: float, end: float,
                     tol: float = TIME_EPS) -> list[Record]:
    hits = [
        record for record in records
        if record.device == device
        and start - tol <= record.time <= end + tol
    ]
    hits.sort(key=lambda record: (record.time, record.line))
    return hits


def expected_decision_code(info: Optional[LineInfo], retained_ids: set[str]) -> str:
    if info is None:
        return ""
    if info.status == "header":
        return "I_HEADER"
    if info.status == "malformed":
        return "E_MALFORMED_LINE"
    if info.status == "duplicate":
        return "D_DUPLICATE_ID"
    if info.status == "unknown":
        return "E_UNKNOWN_STATE"
    record = info.record
    assert record is not None
    if record.missing_duration:
        return "W_DURATION_MISSING"
    if record.zero_duration:
        return "W_DURATION_ZERO"
    if record.out_of_order:
        return "W_OUT_OF_ORDER_TIME"
    return "OK_RETAIN" if record.id in retained_ids else "OK_NOT_SELECTED"


def parse_time_rss(stderr_text: str) -> Optional[int]:
    match = re.search(r"Maximum resident set size \(kbytes\):\s*(\d+)",
                      stderr_text or "")
    return int(match.group(1)) if match else None


def parse_cli_tsv(stdout_text: str) -> list[list[str]]:
    reader = csv.reader(io.StringIO(stdout_text), delimiter="\t")
    rows = [row for row in reader if row]
    if rows and rows[0] and rows[0][0] == "segment_id":
        rows = rows[1:]
    return rows


# ---------------------------------------------------------------------------
# Check suite
# ---------------------------------------------------------------------------

def _jsonable(value: Any) -> Any:
    if isinstance(value, dict):
        return {str(key): _jsonable(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [_jsonable(item) for item in value]
    if isinstance(value, (str, int, float, bool)) or value is None:
        return value
    return str(value)


class Suite:
    def __init__(self) -> None:
        self.results: list[dict[str, Any]] = []

    def check(self, name: str, fn: Any) -> dict[str, Any]:
        try:
            output = fn()
            if isinstance(output, dict):
                ok = bool(output.get("pass"))
                detail = str(output.get("detail", ""))
                values = {
                    key: value for key, value in output.items()
                    if key not in {"pass", "detail"}
                }
            else:
                ok, detail, values = output
        except Exception as exc:  # noqa: BLE001 - harness keeps going
            ok = False
            detail = f"verifier exception: {exc!r}"
            values = {"traceback": traceback.format_exc()}
        record = {
            "name": name,
            "pass": bool(ok),
            "detail": detail,
            "values": _jsonable(values or {}),
        }
        self.results.append(record)
        return record

    def values(self, name: str) -> dict[str, Any]:
        for record in self.results:
            if record["name"] == name:
                return record["values"]
        return {}

    @property
    def passed(self) -> bool:
        return all(record["pass"] for record in self.results)


# ---------------------------------------------------------------------------
# Case verification
# ---------------------------------------------------------------------------

def verify_case(dataset_dir: Path | str, run_dir: Path | str,
                binary: Path | str, run_meta: Optional[dict[str, Any]] = None,
                window_seconds: float = WINDOW_SECONDS) -> dict[str, Any]:
    dataset = Path(dataset_dir)
    run = Path(run_dir)
    binary_path = Path(binary)
    suite = Suite()

    try:
        archive = load_archive(dataset / "archive.txt")
        stream = parse_segment_stream(dataset / "segments.txt",
                                      set(archive.labels))
        metrics_path = run / "metrics.json"
        metrics = (
            json.loads(metrics_path.read_text(encoding="utf-8"))
            if metrics_path.exists() else {}
        )
        retention_rows = load_retention_rows(run / "retention.tsv")
    except Exception as exc:  # noqa: BLE001
        suite.check("inputs_loadable", lambda: {
            "pass": False,
            "detail": f"cannot load inputs: {exc!r}",
            "traceback": traceback.format_exc(),
        })
        return {"pass": False, "checks": suite.results, "key_metrics": {}}

    label_index = archive.index
    state_count = len(archive.labels)
    ret_ids = [row.get("segment_id", "") for row in retention_rows]
    ret_id_set = set(ret_ids)

    full_duration = [0.0] * state_count
    for record in stream.records:
        full_duration[label_index[record.state]] += record.duration
    retained_duration = [0.0] * state_count
    for segment_id in ret_id_set:
        record = stream.by_id.get(segment_id)
        if record is not None:
            retained_duration[label_index[record.state]] += record.duration
    full_total = sum(full_duration)
    retained_total = sum(retained_duration)
    full_share = [
        full_duration[s] / full_total if full_total > 0 else 0.0
        for s in range(state_count)
    ]
    retained_share = [
        retained_duration[s] / retained_total if retained_total > 0 else 0.0
        for s in range(state_count)
    ]
    final_dev_pp = [
        abs(retained_share[s] - archive.shares[s]) * 100.0
        for s in range(state_count)
    ]
    max_final_dev = max(final_dev_pp, default=0.0)

    anomaly_records = [
        record for record in stream.records
        if is_anomaly_state(record.state)
    ]
    anomaly_by_device: dict[str, list[Record]] = defaultdict(list)
    records_by_device: dict[str, list[Record]] = defaultdict(list)
    for record in stream.records:
        records_by_device[record.device].append(record)
    for record in anomaly_records:
        anomaly_by_device[record.device].append(record)
    events = [
        {
            "id": record.id,
            "device": record.device,
            "time": record.time,
            "end": record.time + window_seconds,
            "line": record.line,
            "time_token": record.time_token,
        }
        for record in anomaly_records
    ]
    retention_records = [
        stream.by_id[segment_id]
        for segment_id in ret_ids
        if segment_id in stream.by_id
    ]

    def check_artifacts() -> dict[str, Any]:
        sizes = {
            name: ((run / name).stat().st_size if (run / name).is_file() else 0)
            for name in REQUIRED_ARTIFACTS
        }
        missing = [name for name, size in sizes.items() if size == 0]
        return {
            "pass": not missing,
            "detail": (
                "all required artifacts present"
                if not missing else f"missing/empty artifacts: {missing}"
            ),
            "sizes": sizes,
        }

    suite.check("artifacts_present", check_artifacts)

    def check_retention_basic() -> dict[str, Any]:
        errors: list[str] = []
        count = len(retention_rows)
        capacity = int(metrics.get("retention", {}).get(
            "capacity_limit", CAPACITY_LIMIT))
        if count > capacity:
            errors.append(f"retention count {count} exceeds capacity {capacity}")
        if len(ret_id_set) != count:
            errors.append("duplicate segment ids inside retention.tsv")
        unknown = [segment_id for segment_id in ret_ids
                   if segment_id not in stream.by_id]
        if unknown:
            errors.append(
                f"{len(unknown)} retained ids absent from input: {unknown[:5]}"
            )
        mismatches: list[str] = []
        for row in retention_rows:
            record = stream.by_id.get(row.get("segment_id", ""))
            if record is None:
                continue
            if row.get("device_id") != record.device:
                mismatches.append(f"{record.id}: device")
            if row.get("state") != record.state:
                mismatches.append(f"{record.id}: state")
            row_duration = parse_number(row.get("duration_seconds", ""))
            row_time = parse_number(row.get("entry_time_seconds", ""))
            row_line = parse_number(row.get("line_no", ""))
            if row_duration is None or abs(
                row_duration - record.duration
            ) > 1e-9 + 1e-10 * max(1.0, abs(record.duration)):
                mismatches.append(f"{record.id}: duration")
            if row_time is None or abs(row_time - record.time) > 1e-5:
                mismatches.append(
                    f"{record.id}: time {row_time} != {record.time}"
                )
            if row_line is None or int(row_line) != record.line:
                mismatches.append(f"{record.id}: line_no")
        if mismatches:
            errors.append(
                f"{len(mismatches)} retention row mismatches; first: {mismatches[:3]}"
            )
        return {
            "pass": not errors,
            "detail": "; ".join(errors) or (
                f"retention has {count} unique ids, all traceable and consistent"
            ),
            "count": count,
            "capacity": capacity,
            "unique_ids": len(ret_id_set),
        }

    suite.check("retention_basic_integrity", check_retention_basic)

    def check_requirement_1() -> dict[str, Any]:
        per_state = {
            archive.labels[s]: round(final_dev_pp[s], 6)
            for s in range(state_count)
        }
        pass_a = max_final_dev <= 3.0 + PP_EPS
        pass_b = max_final_dev <= 4.0 + PP_EPS
        return {
            "pass": pass_a,
            "detail": (
                f"max per-state duration deviation {max_final_dev:.4f} pp "
                f"(A<=3: {pass_a}, B<=4: {pass_b})"
            ),
            "max_abs_dev_pp": round(max_final_dev, 9),
            "per_state_dev_pp": per_state,
            "pass_3pp": pass_a,
            "pass_4pp": pass_b,
        }

    suite.check("requirement_1_composition_3pp", check_requirement_1)

    def check_archive_alignment() -> dict[str, Any]:
        deviations = [
            abs(full_share[s] - archive.shares[s]) * 100.0
            for s in range(state_count)
        ]
        worst = max(deviations, default=0.0)
        return {
            "pass": worst <= 0.5,
            "detail": (
                f"recomputed full-stream shares vs archive differ by at most "
                f"{worst:.5f} pp"
            ),
            "max_archive_full_diff_pp": round(worst, 9),
            "archive_sum": round(sum(archive.shares), 9),
        }

    suite.check("archive_crosscheck", check_archive_alignment)

    def check_manifest() -> dict[str, Any]:
        manifest_path = dataset / "manifest.json"
        if not manifest_path.exists():
            return {
                "pass": True,
                "detail": "no manifest.json; anomaly events derived from stream",
                "manifest_used": False,
            }
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest_events = manifest.get("events", [])
        problems: list[Any] = []
        matched = 0
        for event in manifest_events:
            event_time = float(event["time"])
            same = [
                record for record in anomaly_records
                if record.device == event["device"]
                and abs(record.time - event_time) < 1e-6
            ]
            impact_id = event.get("impact_segment_id")
            if same and impact_id in stream.by_id:
                matched += 1
            else:
                problems.append(event.get("event_index"))
        ok = (
            len(manifest_events) == len(anomaly_records)
            and matched == len(manifest_events)
            and not problems
        )
        return {
            "pass": ok,
            "detail": (
                f"manifest events {len(manifest_events)} vs stream anomaly "
                f"records {len(anomaly_records)}, matched {matched}"
            ),
            "manifest_used": True,
            "manifest_events": len(manifest_events),
            "stream_anomaly_records": len(anomaly_records),
            "problems": problems,
        }

    suite.check("manifest_crosscheck", check_manifest)

    def check_anomaly_coverage() -> dict[str, Any]:
        device_rows = []
        all_device_pass = True
        total_anomaly = len(anomaly_records)
        total_retained = sum(
            1 for record in anomaly_records if record.id in ret_id_set
        )
        for device in sorted(anomaly_by_device):
            records = anomaly_by_device[device]
            retained = sum(1 for record in records if record.id in ret_id_set)
            coverage = retained / len(records) if records else 1.0
            device_pass = coverage >= 0.90 - 1e-12
            all_device_pass = all_device_pass and device_pass
            device_rows.append({
                "device": device,
                "anomaly_total": len(records),
                "anomaly_retained": retained,
                "coverage": round(coverage, 9),
                "pass_90pct": device_pass,
            })
        global_coverage = total_retained / total_anomaly if total_anomaly else 1.0
        ok = (
            total_anomaly > 0
            and global_coverage >= 0.90 - 1e-12
            and all_device_pass
        )
        return {
            "pass": ok,
            "detail": (
                f"anomaly retained {total_retained}/{total_anomaly} = "
                f"{global_coverage:.4f}; per-device >=90%: {all_device_pass}"
            ),
            "anomaly_total": total_anomaly,
            "anomaly_retained": total_retained,
            "coverage_ratio": round(global_coverage, 9),
            "devices": device_rows,
        }

    suite.check("requirement_2_anomaly_coverage_90", check_anomaly_coverage)

    def check_window_retrieval() -> dict[str, Any]:
        window_rows = []
        pooled: dict[str, list[int]] = defaultdict(lambda: [0, 0])
        all_pass = True
        min_event_ratio = 1.0
        for event in events:
            denominator = 0
            retrieved = 0
            for record in records_by_device.get(event["device"], []):
                if event["time"] - TIME_EPS <= record.time <= event["end"] + TIME_EPS:
                    denominator += 1
                    if record.id in ret_id_set:
                        retrieved += 1
            ratio = retrieved / denominator if denominator else 1.0
            event_pass = ratio >= 0.85 - 1e-12
            all_pass = all_pass and event_pass
            min_event_ratio = min(min_event_ratio, ratio)
            pooled[event["device"]][0] += denominator
            pooled[event["device"]][1] += retrieved
            window_rows.append({
                "device": event["device"],
                "event_id": event["id"],
                "event_line": event["line"],
                "event_time": round(event["time"], 6),
                "window_end": round(event["end"], 6),
                "denominator": denominator,
                "retrieved": retrieved,
                "ratio": round(ratio, 9),
                "pass_85pct": event_pass,
            })
        device_rows = []
        for device in sorted(pooled):
            denominator, retrieved = pooled[device]
            ratio = retrieved / denominator if denominator else 1.0
            device_pass = ratio >= 0.85 - 1e-12
            all_pass = all_pass and device_pass
            device_rows.append({
                "device": device,
                "window_denominator": denominator,
                "window_retrieved": retrieved,
                "window_ratio": round(ratio, 9),
                "pass_85pct": device_pass,
            })
        return {
            "pass": all_pass,
            "detail": (
                f"{len(window_rows)} event windows, min per-event ratio "
                f"{min_event_ratio:.4f}; every event and every anomaly device "
                f">=85%"
            ),
            "windows": window_rows,
            "device_pooled": device_rows,
            "min_event_ratio": round(min_event_ratio, 9),
        }

    suite.check("requirement_2_window_retrieval_85", check_window_retrieval)

    def check_periods() -> dict[str, Any]:
        total_lines = stream.total_lines
        full_bin_duration = [[0.0] * state_count for _ in range(BIN_COUNT)]
        ret_bin_duration = [[0.0] * state_count for _ in range(BIN_COUNT)]
        full_bin_count = [0] * BIN_COUNT
        ret_bin_count = [0] * BIN_COUNT
        anomaly_full_bin = [0] * BIN_COUNT
        anomaly_ret_bin = [0] * BIN_COUNT
        for record in stream.records:
            bin_index = bin_for_line(record.line, total_lines)
            state_id = label_index[record.state]
            full_bin_duration[bin_index][state_id] += record.duration
            full_bin_count[bin_index] += 1
            if is_anomaly_state(record.state):
                anomaly_full_bin[bin_index] += 1
        for segment_id in ret_id_set:
            record = stream.by_id.get(segment_id)
            if record is None:
                continue
            bin_index = bin_for_line(record.line, total_lines)
            state_id = label_index[record.state]
            ret_bin_duration[bin_index][state_id] += record.duration
            ret_bin_count[bin_index] += 1
            if is_anomaly_state(record.state):
                anomaly_ret_bin[bin_index] += 1
        rows = []
        present_bins = 0
        retained_bins = 0
        worst_period_dev = 0.0
        all_period_pass = True
        for bin_index in range(BIN_COUNT):
            full_total_bin = sum(full_bin_duration[bin_index])
            ret_total_bin = sum(ret_bin_duration[bin_index])
            deviations = []
            for state_id, label in enumerate(archive.labels):
                if full_total_bin > 0:
                    full_share_bin = (
                        full_bin_duration[bin_index][state_id] / full_total_bin
                    )
                elif full_bin_count[bin_index]:
                    state_count_in_bin = sum(
                        1 for record in stream.records
                        if bin_for_line(record.line, total_lines) == bin_index
                        and record.state == label
                    )
                    full_share_bin = state_count_in_bin / full_bin_count[bin_index]
                else:
                    full_share_bin = 0.0
                if ret_total_bin > 0:
                    ret_share_bin = (
                        ret_bin_duration[bin_index][state_id] / ret_total_bin
                    )
                elif ret_bin_count[bin_index]:
                    state_count_in_ret_bin = sum(
                        1 for rid in ret_id_set
                        if bin_for_line(stream.by_id[rid].line, total_lines)
                        == bin_index
                        and stream.by_id[rid].state == label
                    )
                    ret_share_bin = state_count_in_ret_bin / ret_bin_count[bin_index]
                else:
                    ret_share_bin = 0.0
                deviation = abs(ret_share_bin - full_share_bin) * 100.0
                deviations.append(round(deviation, 6))
                worst_period_dev = max(worst_period_dev, deviation)
            bin_max = max(deviations, default=0.0)
            period_pass = bin_max <= 6.0 + PP_EPS
            all_period_pass = all_period_pass and period_pass
            if anomaly_full_bin[bin_index] > 0:
                present_bins += 1
            if anomaly_ret_bin[bin_index] > 0:
                retained_bins += 1
            rows.append({
                "bin": bin_index,
                "full_count": full_bin_count[bin_index],
                "retained_count": ret_bin_count[bin_index],
                "anomaly_full": anomaly_full_bin[bin_index],
                "anomaly_retained": anomaly_ret_bin[bin_index],
                "max_abs_dev_pp": round(bin_max, 6),
                "dev_pp_by_state": dict(zip(archive.labels, deviations)),
                "pass_6pp": period_pass,
            })
        ok = present_bins >= 6 and retained_bins >= 6 and all_period_pass
        return {
            "pass": ok,
            "detail": (
                f"anomaly present in {present_bins}/8 bins, retained in "
                f"{retained_bins}/8; worst period/state deviation "
                f"{worst_period_dev:.4f} pp (<=6 required)"
            ),
            "anomaly_bins_present": present_bins,
            "anomaly_bins_retained": retained_bins,
            "worst_period_dev_pp": round(worst_period_dev, 9),
            "periods": rows,
        }

    suite.check("requirement_5_eight_periods", check_periods)

    def check_drift_trace() -> dict[str, Any]:
        trace_path = run / "drift_trace.tsv"
        if not trace_path.exists():
            return {
                "pass": False,
                "detail": "drift_trace.tsv missing; rebuild the component",
            }
        with trace_path.open("r", encoding="utf-8", newline="") as handle:
            reader = csv.DictReader(handle, delimiter="\t")
            headers = reader.fieldnames or []
            ret_columns = [f"ret_{label}_pct" for label in archive.labels]
            missing_columns = [col for col in ret_columns if col not in headers]
            if missing_columns:
                return {
                    "pass": False,
                    "detail": f"drift_trace.tsv missing columns {missing_columns}",
                }
            prefix_duration = [0.0] * state_count
            prefix_total = 0.0
            my_violations = 0
            window_moments = 0
            window_violations = 0
            my_max = 0.0
            max_column_gap = 0.0
            in_window_mismatches = 0
            alignment_errors = 0
            rows_seen = 0
            last_ret_share: Optional[list[float]] = None
            for row in reader:
                moment_index = rows_seen
                rows_seen += 1
                if moment_index >= len(stream.records):
                    alignment_errors += 1
                    continue
                record = stream.records[moment_index]
                if (parse_number(row.get("moment")) != moment_index + 1
                        or parse_number(row.get("line")) != record.line):
                    alignment_errors += 1
                state_id = label_index[record.state]
                prefix_duration[state_id] += record.duration
                prefix_total += record.duration
                prefix_share = [
                    prefix_duration[s] / prefix_total if prefix_total > 0 else 0.0
                    for s in range(state_count)
                ]
                trace_ret = [
                    (parse_number(row.get(col)) or 0.0) / 100.0
                    for col in ret_columns
                ]
                last_ret_share = trace_ret
                deviations = [
                    abs(trace_ret[s] - prefix_share[s]) * 100.0
                    for s in range(state_count)
                ]
                moment_max = max(deviations, default=0.0)
                my_max = max(my_max, moment_max)
                column_max = parse_number(row.get("max_abs_dev_pp")) or 0.0
                max_column_gap = max(max_column_gap,
                                      abs(moment_max - column_max))
                if moment_max > 5.0 + PP_EPS:
                    my_violations += 1
                in_window = any(
                    event["device"] == record.device
                    and event["time"] - TIME_EPS <= record.time
                    <= event["end"] + TIME_EPS
                    for event in events
                )
                if int(parse_number(row.get("in_window")) or 0) != int(in_window):
                    in_window_mismatches += 1
                if in_window:
                    window_moments += 1
                    if moment_max > 5.0 + PP_EPS:
                        window_violations += 1
        moments = len(stream.records)
        rate = my_violations / moments if moments else 0.0
        window_rate = (
            window_violations / window_moments if window_moments else 0.0
        )
        anchor_gap = 0.0
        if last_ret_share is not None and retained_total > 0:
            anchor_gap = max(
                abs(last_ret_share[s] - retained_share[s]) * 100.0
                for s in range(state_count)
            )
        metrics_drift = metrics.get("drift", {})
        ok = (
            rows_seen == moments
            and alignment_errors == 0
            and max_column_gap <= 1e-3
            and in_window_mismatches == 0
            and rate <= 0.05 + 1e-12
            and window_rate <= 0.05 + 1e-12
            and anchor_gap <= 1e-3
        )
        detail = (
            f"independent replay of {moments} moments: violations "
            f"{my_violations} ({rate:.4%}, limit 5%); window moments "
            f"{window_moments}, violations {window_violations} "
            f"({window_rate:.4%}); max dev {my_max:.4f} pp"
        )
        return {
            "pass": ok,
            "detail": detail,
            "moments": moments,
            "violating_moments": my_violations,
            "violation_rate": round(rate, 12),
            "max_abs_dev_pp": round(my_max, 9),
            "window_moments": window_moments,
            "window_violating_moments": window_violations,
            "window_violation_rate": round(window_rate, 12),
            "trace_column_max_gap_pp": round(max_column_gap, 9),
            "in_window_mismatches": in_window_mismatches,
            "alignment_errors": alignment_errors,
            "final_anchor_gap_pp": round(anchor_gap, 9),
            "metrics_violating_moments": metrics_drift.get(
                "violating_moments_gt_5pp"),
            "metrics_violation_rate": metrics_drift.get("violation_rate"),
        }

    suite.check("requirement_3_drift_trace_exact", check_drift_trace)

    def check_decisions() -> dict[str, Any]:
        decisions_path = run / "decisions.tsv"
        if not decisions_path.exists():
            return {"pass": False, "detail": "decisions.tsv missing"}
        with decisions_path.open("r", encoding="utf-8", newline="") as handle:
            decision_rows = list(csv.DictReader(handle, delimiter="\t"))
        errors: list[str] = []
        code_counts: Counter = Counter()
        retained_action_ids: set[str] = set()
        if len(decision_rows) != stream.total_lines:
            errors.append(
                f"decisions rows {len(decision_rows)} != input physical lines "
                f"{stream.total_lines}"
            )
        for index, row in enumerate(decision_rows, start=1):
            code = row.get("code", "") or ""
            code_counts[code] += 1
            line_number = parse_number(row.get("line_no", ""))
            if line_number is None or int(line_number) != index:
                errors.append(f"decision row {index} has bad line_no")
            info = (
                stream.line_infos[index - 1]
                if index - 1 < len(stream.line_infos) else None
            )
            expected = expected_decision_code(info, ret_id_set)
            if expected and code != expected:
                raw = info.raw[:100] if info else ""
                errors.append(
                    f"line {index}: code {code!r} != independent {expected!r} "
                    f"({raw})"
                )
            action = row.get("action", "") or ""
            if action in {"RETAIN_IN_SAMPLE", "RETAIN_BOUNDARY_RECORD"}:
                retained_action_ids.add(row.get("segment_id", "") or "")
        independent_code_counts = Counter(
            expected_decision_code(info, ret_id_set)
            for info in stream.line_infos
        )
        boundary_counts = {
            code: code_counts.get(code, 0) for code in BOUNDARY_CODES
        }
        for code in BOUNDARY_CODES:
            if code_counts.get(code, 0) == 0:
                errors.append(f"boundary disposition code absent: {code}")
            if code_counts.get(code, 0) != independent_code_counts.get(code, 0):
                errors.append(
                    f"count mismatch for {code}: artifact "
                    f"{code_counts.get(code, 0)} vs independent "
                    f"{independent_code_counts.get(code, 0)}"
                )
        if retained_action_ids != ret_id_set:
            only_decisions = retained_action_ids - ret_id_set
            only_retention = ret_id_set - retained_action_ids
            errors.append(
                f"retained id set differs: decisions-only "
                f"{sorted(only_decisions)[:5]}, retention-only "
                f"{sorted(only_retention)[:5]}"
            )
        return {
            "pass": not errors,
            "detail": (
                "decisions.tsv has one row per physical line; every code and "
                "the retained action set match the independent replay; all six "
                "boundary code families present"
                if not errors else "; ".join(errors[:6])
            ),
            "decision_rows": len(decision_rows),
            "input_lines": stream.total_lines,
            "code_counts": dict(sorted(code_counts.items())),
            "boundary_counts": boundary_counts,
            "status_counts": dict(stream.status_counts),
        }

    suite.check("requirement_8_decisions_boundary_codes", check_decisions)

    def run_cli_query(device: str, start: str, end: str,
                      output: Optional[Path] = None) -> subprocess.CompletedProcess:
        command = [
            str(binary_path), "query",
            "--retention", str(run / "retention.tsv"),
            "--device", device,
            "--start", str(start),
            "--end", str(end),
        ]
        if output is not None:
            command += ["--output", str(output)]
        return subprocess.run(
            command, capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=60,
        )

    def check_query_roundtrip() -> dict[str, Any]:
        errors: list[str] = []
        event_queries_checked = 0
        if not binary_path.exists():
            return {"pass": False,
                    "detail": f"query binary not found: {binary_path}"}
        for event in events:
            start_arg = event["time_token"] or f"{event['time']:.6f}"
            end_arg = f"{event['end']:.6f}"
            process = run_cli_query(event["device"], start_arg, end_arg)
            event_queries_checked += 1
            if process.returncode != 0:
                errors.append(
                    f"CLI query rc={process.returncode} for {event['device']} "
                    f"{start_arg}: {process.stderr[-200:]}"
                )
                continue
            cli_ids = [row[0] for row in parse_cli_tsv(process.stdout)]
            expected_hits = answer_retention(
                retention_records, event["device"], event["time"], event["end"]
            )
            expected_ids = [record.id for record in expected_hits]
            if cli_ids != expected_ids:
                errors.append(
                    f"CLI mismatch {event['device']} {start_arg}: "
                    f"cli={cli_ids[:8]} expected={expected_ids[:8]}"
                )
        empty_cases = [
            ("DEV-NO-SUCH-DEVICE", "0", "100"),
            ("DEV-BG-00", "0", "100"),
        ]
        empty_ok = True
        for device, start, end in empty_cases:
            process = run_cli_query(device, start, end)
            if process.returncode != 0:
                empty_ok = False
                errors.append(f"empty query {device} exited {process.returncode}")
                continue
            rows = parse_cli_tsv(process.stdout)
            lines = process.stdout.splitlines()
            first_line = lines[0] if lines else ""
            if rows or not first_line.startswith("segment_id"):
                empty_ok = False
                errors.append(
                    f"empty query {device} must return header only; got "
                    f"{len(rows)} rows, header={first_line!r}"
                )
        output_file = run / "query_cli_smoke.tsv"
        if events:
            process = run_cli_query(
                events[0]["device"],
                f"{events[0]['time']:.6f}",
                f"{events[0]['end']:.6f}",
                output=output_file,
            )
            if process.returncode != 0 or not output_file.exists():
                errors.append("query --output did not produce a file")

        combined_groups = 0
        query_results_path = run / "query_results.tsv"
        group_ids: dict[int, list[str]] = defaultdict(list)
        group_params: dict[int, tuple[str, float, float, int]] = {}
        if query_results_path.exists():
            with query_results_path.open("r", encoding="utf-8", newline="") as handle:
                for row in csv.DictReader(handle, delimiter="\t"):
                    query_index = int(row["query_index"])
                    group_ids[query_index].append(row["segment_id"])
                    group_params[query_index] = (
                        row["device"],
                        parse_number(row["start"]) or 0.0,
                        parse_number(row["end"]) or 0.0,
                        int(parse_number(row["hit_count"]) or 0),
                    )
            combined_groups = len(group_ids)
            for query_index, ids in group_ids.items():
                device, start, end, hit_count = group_params[query_index]
                expected = [
                    record.id for record in answer_retention(
                        retention_records, device, start, end, tol=1e-4
                    )
                ]
                if ids != expected:
                    errors.append(
                        f"query_results group {query_index} ids/order mismatch "
                        f"for {device} [{start},{end}]"
                    )
                if hit_count != len(ids):
                    errors.append(
                        f"query_results group {query_index} hit_count "
                        f"{hit_count} != rows {len(ids)}"
                    )
        else:
            errors.append("query_results.tsv missing")
        return {
            "pass": not errors,
            "detail": (
                f"CLI event queries {event_queries_checked} match independent "
                f"filter/sort; empty windows return header-only rc=0 "
                f"({empty_ok}); {combined_groups} query_results groups verified"
                if not errors else "; ".join(errors[:6])
            ),
            "cli_event_queries": event_queries_checked,
            "combined_query_groups": combined_groups,
            "empty_window_header_only": empty_ok,
        }

    suite.check("requirement_6_query_roundtrip", check_query_roundtrip)

    def check_resource_tiers() -> dict[str, Any]:
        performance = metrics.get("performance", {})
        p95 = float(performance.get("process_p95_us", math.inf))
        p99 = float(performance.get("process_p99_us", math.inf))
        rss_metric = int(performance.get("peak_rss_kb", 0) or 0)
        external_rss = (
            int(run_meta["external_rss_kb"])
            if run_meta and run_meta.get("external_rss_kb") else None
        )
        rss_kb = external_rss if external_rss is not None else rss_metric
        rss_source = (
            "/usr/bin/time ru_maxrss" if external_rss is not None
            else "metrics VmHWM/rusage"
        )
        tier_a = (
            p95 <= 40.0 + 1e-9
            and rss_kb <= 65536
            and max_final_dev <= 3.0 + PP_EPS
        )
        tier_b = (
            p95 >= 40.0 - 1e-9
            and p95 <= 60.0 + 1e-9
            and rss_kb <= 49152
            and max_final_dev <= 4.0 + PP_EPS
        )
        combo_pass = tier_a or tier_b
        rss_consistency = (
            abs(rss_metric - external_rss) <= 4096
            if external_rss is not None and rss_metric else True
        )
        latency_order = p95 <= p99 + 1e-9
        errors = []
        if not latency_order:
            errors.append(f"P95 {p95} > P99 {p99}")
        if not rss_consistency:
            errors.append(
                f"RSS metric {rss_metric} KB vs external {external_rss} KB diverge"
            )
        if not combo_pass:
            errors.append(
                f"neither resource combo holds: p95={p95}us rss={rss_kb}KB "
                f"maxdev={max_final_dev:.3f}pp"
            )
        return {
            "pass": not errors,
            "detail": (
                f"P95={p95:.3f} us, RSS={rss_kb} KB ({rss_source}), "
                f"maxdev={max_final_dev:.3f} pp -> tier A={tier_a}, "
                f"tier B={tier_b}"
                if not errors else "; ".join(errors)
            ),
            "p95_us": round(p95, 6),
            "p99_us": round(p99, 6),
            "rss_kb": rss_kb,
            "rss_source": rss_source,
            "metrics_peak_rss_kb": rss_metric,
            "external_rss_kb": external_rss,
            "tier_a": tier_a,
            "tier_b": tier_b,
            "combo_pass": combo_pass,
            "rss_consistency": rss_consistency,
        }

    suite.check("requirement_4_resource_combo", check_resource_tiers)

    def check_component_self_report() -> dict[str, Any]:
        checks = metrics.get("checks", {})
        required = [
            "requirement_2_anomaly_and_windows",
            "requirement_3_long_term_drift",
            "requirement_5_periods",
            "requirement_6_query_roundtrip",
            "overall_pass",
        ]
        bad = [name for name in required if not checks.get(name)]
        if not (checks.get("requirement_4_tier_a")
                or checks.get("requirement_4_tier_b")):
            bad.append("requirement_4_tier")
        return {
            "pass": not bad,
            "detail": (
                "metrics.json self-check flags agree with the independent gates"
                if not bad else f"component self-report failures: {bad}"
            ),
            "metrics_checks": checks,
        }

    suite.check("component_self_report_consistency", check_component_self_report)

    resource_values = suite.values("requirement_4_resource_combo")
    req1_values = suite.values("requirement_1_composition_3pp")
    coverage_values = suite.values("requirement_2_anomaly_coverage_90")
    window_values = suite.values("requirement_2_window_retrieval_85")
    period_values = suite.values("requirement_5_eight_periods")
    drift_values = suite.values("requirement_3_drift_trace_exact")
    key_metrics = {
        "retention_count": len(retention_rows),
        "capacity": int(metrics.get("retention", {}).get(
            "capacity_limit", CAPACITY_LIMIT)),
        "max_final_dev_pp": req1_values.get("max_abs_dev_pp",
                                             round(max_final_dev, 9)),
        "pass_3pp": req1_values.get("pass_3pp", max_final_dev <= 3.0),
        "pass_4pp": req1_values.get("pass_4pp", max_final_dev <= 4.0),
        "anomaly_total": coverage_values.get("anomaly_total",
                                              len(anomaly_records)),
        "anomaly_retained": coverage_values.get("anomaly_retained"),
        "anomaly_coverage": coverage_values.get("coverage_ratio"),
        "min_event_window_ratio": window_values.get("min_event_ratio"),
        "anomaly_bins_present": period_values.get("anomaly_bins_present"),
        "anomaly_bins_retained": period_values.get("anomaly_bins_retained"),
        "worst_period_dev_pp": period_values.get("worst_period_dev_pp"),
        "drift_violation_rate": drift_values.get("violation_rate"),
        "drift_max_dev_pp": drift_values.get("max_abs_dev_pp"),
        "drift_window_violation_rate": drift_values.get("window_violation_rate"),
        "p95_us": resource_values.get("p95_us"),
        "rss_kb": resource_values.get("rss_kb"),
        "rss_source": resource_values.get("rss_source"),
        "tier_a": resource_values.get("tier_a"),
        "tier_b": resource_values.get("tier_b"),
        "combo_pass": resource_values.get("combo_pass"),
        "checks_passed": sum(1 for result in suite.results if result["pass"]),
        "checks_total": len(suite.results),
    }
    return {"pass": suite.passed, "checks": suite.results,
            "key_metrics": key_metrics}


# ---------------------------------------------------------------------------
# Orchestration
# ---------------------------------------------------------------------------

def environment_info(binary: Path) -> dict[str, Any]:
    info: dict[str, Any] = {
        "python": sys.version.split()[0],
        "platform": platform.platform(),
        "cpu_count": os.cpu_count(),
        "cwd": str(REPO_ROOT),
        "time_tool": "/usr/bin/time" if Path("/usr/bin/time").exists()
        else (shutil.which("time") or None),
    }
    if binary.exists():
        stat = binary.stat()
        info["binary"] = str(binary)
        info["binary_size"] = stat.st_size
        info["binary_mtime"] = datetime.fromtimestamp(
            stat.st_mtime, tz=timezone.utc).isoformat()
    return info


def cmd_all(args: argparse.Namespace) -> int:
    root = Path(args.repo_root).resolve()
    binary = Path(args.binary).resolve() if args.binary else DEFAULT_BINARY
    if not binary.exists():
        print(f"error: binary not found: {binary}\n"
              f"build it first: cmake -S {root} -B {root}/build "
              f"-DCMAKE_BUILD_TYPE=Release && cmake --build {root}/build -j",
              file=sys.stderr)
        return 2
    work = Path(args.work)
    if not work.is_absolute():
        work = root / work
    datasets_root = work / "datasets"
    runs_root = work / "runs"
    datasets_root.mkdir(parents=True, exist_ok=True)
    runs_root.mkdir(parents=True, exist_ok=True)

    seeds = [int(part) for part in args.seeds.split(",") if part.strip()]
    lengths = [int(part) for part in args.lengths.split(",") if part.strip()]
    time_tool = (
        "/usr/bin/time" if Path("/usr/bin/time").exists()
        else shutil.which("time")
    )

    cases: list[dict[str, Any]] = []
    all_pass = True
    for length in lengths:
        for seed in seeds:
            name = f"n{length}-s{seed}"
            dataset = datasets_root / name
            run_dir = runs_root / name
            print(f"\n=== case {name} ===", flush=True)
            segments = dataset / "segments.txt"
            if not segments.exists() or args.regen:
                generator = [
                    sys.executable,
                    str(root / "tools" / "generate_dataset.py"),
                    "--length", str(length),
                    "--seed", str(seed),
                    "--edge-count", str(args.edge_count),
                    "--out", str(dataset),
                ]
                print("generating dataset:", " ".join(generator), flush=True)
                generated = subprocess.run(
                    generator, cwd=root, capture_output=True, text=True,
                    encoding="utf-8", errors="replace", timeout=600,
                )
                if generated.stdout.strip():
                    print(generated.stdout.strip(), flush=True)
                if generated.returncode != 0:
                    print(generated.stderr, file=sys.stderr)
                    cases.append({
                        "name": name, "length": length, "seed": seed,
                        "dataset": str(dataset), "run": str(run_dir),
                        "pass": False,
                        "failed_checks": ["dataset_generation"],
                        "key_metrics": {},
                        "meta": {"returncode": generated.returncode},
                    })
                    all_pass = False
                    continue

            shutil.rmtree(run_dir, ignore_errors=True)
            run_dir.mkdir(parents=True, exist_ok=True)
            command: list[str] = []
            if time_tool:
                command += [time_tool, "-v"]
            command += [
                str(binary), "run",
                "--segments", str(dataset / "segments.txt"),
                "--archive", str(dataset / "archive.txt"),
                "--out", str(run_dir),
                "--queries", str(dataset / "queries.txt"),
                "--capacity", str(args.capacity),
            ]
            started = time.monotonic()
            process = subprocess.run(
                command, cwd=root, capture_output=True, text=True,
                encoding="utf-8", errors="replace", timeout=900,
            )
            wall_seconds = time.monotonic() - started
            (run_dir / "run.stdout").write_text(
                process.stdout, encoding="utf-8")
            (run_dir / "run.time.stderr").write_text(
                process.stderr, encoding="utf-8")
            external_rss = parse_time_rss(process.stderr)
            meta = {
                "name": name,
                "length": length,
                "seed": seed,
                "returncode": process.returncode,
                "wall_seconds": round(wall_seconds, 3),
                "external_rss_kb": external_rss,
                "time_tool": time_tool,
                "command": command,
            }
            (run_dir / "run_meta.json").write_text(
                json.dumps(meta, ensure_ascii=False, indent=2),
                encoding="utf-8",
            )
            if process.stdout.strip():
                print(process.stdout.strip(), flush=True)
            if process.returncode != 0:
                print(process.stderr[-3000:], file=sys.stderr)

            verification = verify_case(
                dataset, run_dir, binary, meta, args.window_seconds
            )
            (run_dir / "verification.json").write_text(
                json.dumps(verification, ensure_ascii=False, indent=2),
                encoding="utf-8",
            )
            metrics = verification["key_metrics"]
            failed = [
                result["name"] for result in verification["checks"]
                if not result["pass"]
            ]
            case_pass = verification["pass"] and process.returncode == 0
            all_pass = all_pass and case_pass
            cases.append({
                "name": name,
                "length": length,
                "seed": seed,
                "dataset": str(dataset),
                "run": str(run_dir),
                "pass": case_pass,
                "failed_checks": failed,
                "meta": meta,
                "key_metrics": metrics,
            })
            print(
                f"[{'PASS' if case_pass else 'FAIL'}] {name}: "
                f"dev={metrics.get('max_final_dev_pp')}pp "
                f"p95={metrics.get('p95_us')}us "
                f"rss={metrics.get('rss_kb')}KB "
                f"comboA/B={metrics.get('tier_a')}/{metrics.get('tier_b')} "
                f"driftRate={metrics.get('drift_violation_rate')} "
                f"winRate={metrics.get('drift_window_violation_rate')} "
                f"periodMax={metrics.get('worst_period_dev_pp')}pp "
                f"anomWinMin={metrics.get('min_event_window_ratio')} "
                f"checks={metrics.get('checks_passed')}/"
                f"{metrics.get('checks_total')}",
                flush=True,
            )
            if failed:
                for result in verification["checks"]:
                    if not result["pass"]:
                        print(
                            f"    FAIL {result['name']}: {result['detail']}",
                            flush=True,
                        )

    report = {
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "tool": "tools/acceptance.py",
        "environment": environment_info(binary),
        "window_seconds": args.window_seconds,
        "capacity": args.capacity,
        "cases": cases,
        "all_pass": all_pass,
    }
    report_path = work / REPORT_NAME
    report_path.write_text(
        json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8"
    )
    print(f"\nacceptance report: {report_path}", flush=True)
    print("ALL CASES PASS" if all_pass else "SOME CASES FAILED", flush=True)
    return 0 if all_pass else 1


def cmd_verify_one(args: argparse.Namespace) -> int:
    binary = Path(args.binary).resolve() if args.binary else DEFAULT_BINARY
    run_dir = Path(args.run).resolve()
    dataset = Path(args.dataset).resolve()
    meta: Optional[dict[str, Any]] = None
    meta_path = run_dir / "run_meta.json"
    if meta_path.exists():
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
    verification = verify_case(
        dataset, run_dir, binary, meta, args.window_seconds
    )
    (run_dir / "verification.json").write_text(
        json.dumps(verification, ensure_ascii=False, indent=2),
        encoding="utf-8",
    )
    for result in verification["checks"]:
        print(f"[{'PASS' if result['pass'] else 'FAIL'}] "
              f"{result['name']}: {result['detail']}")
    print("\nkey metrics:")
    print(json.dumps(verification["key_metrics"], ensure_ascii=False, indent=2))
    return 0 if verification["pass"] else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Independent acceptance verifier for the acoustic "
                    "retention chain.")
    subparsers = parser.add_subparsers(dest="command", required=True)

    all_parser = subparsers.add_parser(
        "all",
        help="generate datasets, run the component and verify the matrix")
    all_parser.add_argument("--repo-root", default=str(REPO_ROOT))
    all_parser.add_argument("--work", default="work/acceptance",
                            help="working root for datasets/runs/report")
    all_parser.add_argument("--binary", default=str(DEFAULT_BINARY))
    all_parser.add_argument("--seeds", default="11,2024")
    all_parser.add_argument("--lengths", default="20000,300000")
    all_parser.add_argument("--edge-count", type=int, default=96)
    all_parser.add_argument("--capacity", type=int, default=CAPACITY_LIMIT)
    all_parser.add_argument("--window-seconds", type=float,
                            default=WINDOW_SECONDS)
    all_parser.add_argument("--regen", action="store_true",
                            help="regenerate datasets even if present")
    all_parser.set_defaults(func=cmd_all)

    one_parser = subparsers.add_parser(
        "verify-one", help="verify one existing run directory")
    one_parser.add_argument("--dataset", required=True)
    one_parser.add_argument("--run", required=True)
    one_parser.add_argument("--binary", default=str(DEFAULT_BINARY))
    one_parser.add_argument("--window-seconds", type=float,
                            default=WINDOW_SECONDS)
    one_parser.set_defaults(func=cmd_verify_one)
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
