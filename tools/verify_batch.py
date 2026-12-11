#!/usr/bin/env python3
"""Independent verifier for the MYCOBATCH/1 stream and result directory.

This file intentionally does not link to the C++ implementation.  It decodes
the on-disk framing itself, recomputes every histogram with NumPy, applies the
documented anomaly/decision rule, and compares the result with regions.jsonl,
the sorted recheck tables, unjudgeable.tsv and summary.json.
"""

from __future__ import annotations

import argparse
import json
import math
import mmap
import os
import struct
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, Iterator, List, Mapping, Sequence, Tuple

import numpy as np

FILE_HEADER = struct.Struct("<8sIIQQ")
RECORD_HEADER = struct.Struct("<IHHQQIIIIIIIIIIHHHHQ")
FILE_MAGIC = b"MYCOBAT1"
RECORD_MAGIC = 0x3143524D
VERSION = 1
MAX_RECORD_PAYLOAD = 64 * 1024 * 1024

METRICS = ("entropy", "spread", "collision", "variance", "range")
REASONS = (
    "none",
    "invalid_dimensions",
    "size_overflow",
    "length_mismatch",
    "no_effective_pixels",
    "insufficient_samples",
    "region_out_of_range",
)


class VerifyError(RuntimeError):
    pass


@dataclass(frozen=True)
class Record:
    sequence: int
    shed: str
    batch: str
    image: str
    width: int
    height: int
    region_count: int
    min_samples: int
    metric: int
    threshold_ppm: int
    gray_len: int
    mask_len: int
    gray_offset: int
    mask_offset: int


def decode_id(raw) -> str:
    return bytes(raw).decode("utf-8", "surrogateescape")


def iter_records(path: Path) -> Iterator[Tuple[Record, mmap.mmap]]:
    with path.open("rb") as handle:
        size = os.fstat(handle.fileno()).st_size
        if size == 0:
            return
        with mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as mapping:
            view = mapping
            if size < FILE_HEADER.size:
                raise VerifyError("truncated file header")
            magic, version, header_size, flags, declared = FILE_HEADER.unpack_from(view, 0)
            if magic != FILE_MAGIC:
                raise VerifyError(f"bad file magic: {magic!r}")
            if version != VERSION or header_size != FILE_HEADER.size or flags != 0:
                raise VerifyError(f"unsupported file header: version={version} size={header_size} flags={flags}")
            offset = FILE_HEADER.size
            count = 0
            while offset < size:
                if size - offset < RECORD_HEADER.size:
                    raise VerifyError(f"truncated record header at {offset}")
                fields = RECORD_HEADER.unpack_from(view, offset)
                (
                    record_magic,
                    record_version,
                    record_header_size,
                    payload_bytes,
                    sequence,
                    width,
                    height,
                    region_count,
                    min_samples,
                    metric,
                    threshold_ppm,
                    gray_len,
                    mask_len,
                    record_flags,
                    reserved,
                    shed_len,
                    batch_len,
                    image_len,
                    reserved2,
                    reserved3,
                ) = fields
                if record_magic != RECORD_MAGIC:
                    raise VerifyError(f"bad record magic at {offset}")
                if record_version != VERSION or record_header_size != RECORD_HEADER.size:
                    raise VerifyError(f"bad record header at {offset}")
                if record_flags != 0 or metric >= len(METRICS):
                    raise VerifyError(f"bad record flags/metric at {offset}")
                if payload_bytes > MAX_RECORD_PAYLOAD:
                    raise VerifyError(f"oversized record at {offset}")
                if shed_len + batch_len + image_len + gray_len + mask_len != payload_bytes:
                    raise VerifyError(f"record length sum mismatch at {offset}")
                payload_start = offset + RECORD_HEADER.size
                payload_end = payload_start + payload_bytes
                if payload_end > size:
                    raise VerifyError(f"truncated record payload at {offset}")
                shed_off = payload_start
                batch_off = shed_off + shed_len
                image_off = batch_off + batch_len
                gray_off = image_off + image_len
                mask_off = gray_off + gray_len
                record = Record(
                    sequence=sequence,
                    shed=decode_id(view[shed_off:batch_off]),
                    batch=decode_id(view[batch_off:image_off]),
                    image=decode_id(view[image_off:gray_off]),
                    width=width,
                    height=height,
                    region_count=region_count,
                    min_samples=min_samples,
                    metric=metric,
                    threshold_ppm=threshold_ppm,
                    gray_len=gray_len,
                    mask_len=mask_len,
                    gray_offset=gray_off,
                    mask_offset=mask_off,
                )
                yield record, view
                count += 1
                offset = payload_end
            if declared != 0xFFFFFFFFFFFFFFFF and declared != count:
                raise VerifyError(f"declared record count {declared} != actual {count}")


def score_ppm(counts: np.ndarray, metric: int) -> Tuple[float, int]:
    counts = counts.astype(np.float64, copy=False)
    total = float(counts.sum())
    if total <= 0:
        return 0.0, 0
    if metric == 0:
        p = counts[counts > 0] / total
        value = float(-(p * np.log2(p)).sum() / 8.0)
    elif metric == 1:
        value = 1.0 - float(counts.max() / total)
    elif metric == 2:
        p = counts[counts > 0] / total
        value = 1.0 - float((p * p).sum())
    elif metric == 3:
        gray = np.arange(256, dtype=np.float64)
        mean = float((gray * counts).sum() / total)
        value = float((((gray - mean) ** 2) * counts).sum() / total / 16384.0)
    elif metric == 4:
        present = np.flatnonzero(counts)
        value = float((present[-1] - present[0]) / 255.0)
    else:
        raise VerifyError(f"unknown metric {metric}")
    value = min(1.0, max(0.0, value))
    return value, min(1_000_000, int(value * 1_000_000.0 + 0.5))


@dataclass
class ExpectedRegion:
    counts: np.ndarray
    effective: int
    judgeable: bool
    decision: str
    reason: str
    anomaly: float
    anomaly_ppm: int


def expected_for_record(record: Record, view) -> Tuple[
    Dict[int, ExpectedRegion], Dict[int, str], bool
]:
    expected: Dict[int, ExpectedRegion] = {}
    invalid: Dict[int, str] = {}
    expected_pixels = record.width * record.height
    if record.width == 0 or record.height == 0:
        return expected, {0: "invalid_dimensions"}, False
    if record.gray_len != expected_pixels or record.mask_len != expected_pixels:
        return expected, {0: "length_mismatch"}, False
    gray = np.frombuffer(view, dtype=np.uint8, count=record.gray_len, offset=record.gray_offset)
    mask = np.frombuffer(view, dtype=np.uint8, count=record.mask_len, offset=record.mask_offset)
    valid_limit = min(record.region_count, 255)
    if valid_limit:
        values = np.unique(mask)
        for raw_region in values:
            region = int(raw_region)
            if region == 0:
                continue
            if region > valid_limit:
                invalid[region] = "region_out_of_range"
                continue
            selected = gray[mask == raw_region]
            effective = int(selected.size)
            if effective == 0:
                continue
            counts = np.bincount(selected, minlength=256).astype(np.uint64)
            anomaly, ppm = score_ppm(counts, record.metric)
            if effective < record.min_samples:
                judgeable = False
                decision = "unjudgeable"
                reason = "insufficient_samples"
                invalid[region] = reason
            else:
                judgeable = True
                decision = "recheck" if ppm >= record.threshold_ppm else "clear"
                reason = "none"
            expected[region] = ExpectedRegion(
                counts=counts,
                effective=effective,
                judgeable=judgeable,
                decision=decision,
                reason=reason,
                anomaly=anomaly,
                anomaly_ppm=ppm,
            )
    else:
        for raw_region in np.unique(mask):
            region = int(raw_region)
            if region != 0:
                invalid[region] = "region_out_of_range"
    if not expected and not invalid:
        invalid[0] = "no_effective_pixels"
        return expected, invalid, False
    return expected, invalid, bool(expected)


def load_jsonl_regions(path: Path) -> Dict[Tuple[str, str, str, int], Mapping[str, object]]:
    result: Dict[Tuple[str, str, str, int], Mapping[str, object]] = {}
    with path.open("r", encoding="utf-8", errors="surrogateescape") as handle:
        for line_number, line in enumerate(handle, 1):
            if not line.strip():
                continue
            item = json.loads(line)
            if item.get("type") != "region":
                continue
            key = (item["shed"], item["batch"], item["image"], int(item["region"]))
            if key in result:
                raise VerifyError(f"duplicate region record in {path}: {key}")
            result[key] = item
    return result


def tsv_rows(path: Path) -> List[List[str]]:
    with path.open("r", encoding="utf-8", errors="surrogateescape") as handle:
        header = handle.readline().rstrip("\n").split("\t")
        rows = []
        for line in handle:
            if line.startswith("#"):
                continue
            if not line.strip():
                continue
            rows.append(line.rstrip("\n").split("\t"))
        if header and rows and len(rows[0]) != len(header):
            raise VerifyError(f"malformed TSV row in {path}")
        return rows


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("batch", type=Path)
    parser.add_argument("--out", type=Path, required=True, help="result directory")
    parser.add_argument("--max-images", type=int, default=0, help="optional verification subset")
    args = parser.parse_args(argv)

    out = args.out
    summary = json.loads((out / "summary.json").read_text(encoding="utf-8"))
    if summary.get("status") != "ok":
        raise VerifyError(f"run status is not ok: {summary.get('error')}")

    actual_regions = load_jsonl_regions(out / "regions.jsonl")
    seen_keys = set()
    expected_region_count = 0
    expected_judgeable = 0
    expected_insufficient = 0
    expected_out_of_range = 0
    expected_invalid_records = 0
    expected_recheck = 0
    expected_clear = 0
    expected_images = 0
    expected_images_judgeable = 0
    expected_image_invalid = 0
    expected_effective = 0
    expected_present = 0
    region_records = 0
    recheck_by_shed: Dict[str, List[float]] = defaultdict(list)

    for index, (record, view) in enumerate(iter_records(args.batch)):
        if args.max_images and index >= args.max_images:
            break
        expected_images += 1
        expected, invalid, image_judgeable = expected_for_record(record, view)
        if image_judgeable:
            expected_images_judgeable += 1
        expected_present += len(expected)
        expected_effective += sum(item.effective for item in expected.values())
        expected_insufficient += sum(
            1 for item in expected.values() if item.reason == "insufficient_samples"
        )
        expected_out_of_range += sum(
            1 for reason in invalid.values() if reason == "region_out_of_range"
        )
        expected_invalid_records += len(invalid)
        expected_image_invalid += sum(
            1 for reason in invalid.values()
            if reason
            in {
                "invalid_dimensions",
                "length_mismatch",
                "no_effective_pixels",
                "size_overflow",
            }
        )

        for region, item in expected.items():
            key = (record.shed, record.batch, record.image, region)
            if key in seen_keys:
                raise VerifyError(f"duplicate expected key {key}")
            seen_keys.add(key)
            if key not in actual_regions:
                raise VerifyError(f"missing region in regions.jsonl: {key}")
            actual = actual_regions[key]
            counts = [int(v) for v in actual["counts"]]
            if len(counts) != 256:
                raise VerifyError(f"wrong bin count for {key}: {len(counts)}")
            if counts != [int(v) for v in item.counts.tolist()]:
                raise VerifyError(f"histogram mismatch for {key}")
            if int(actual["effective_pixels"]) != item.effective:
                raise VerifyError(f"effective pixel mismatch for {key}")
            if bool(actual["judgeable"]) != item.judgeable:
                raise VerifyError(f"judgeable mismatch for {key}")
            if str(actual["decision"]) != item.decision:
                raise VerifyError(
                    f"decision mismatch for {key}: {actual['decision']} != {item.decision}"
                )
            if int(actual["anomaly_ppm"]) != item.anomaly_ppm:
                if abs(int(actual["anomaly_ppm"]) - item.anomaly_ppm) > 1:
                    raise VerifyError(
                        f"anomaly mismatch for {key}: {actual['anomaly_ppm']} != {item.anomaly_ppm}"
                    )
            if item.judgeable:
                expected_judgeable += 1
                recheck_by_shed[record.shed].append(item.anomaly)
                if item.decision == "recheck":
                    expected_recheck += 1
                else:
                    expected_clear += 1
            region_records += 1

    if args.max_images == 0:
        if set(actual_regions) != seen_keys:
            extra = sorted(set(actual_regions) - seen_keys)[:5]
            missing = sorted(seen_keys - set(actual_regions))[:5]
            raise VerifyError(f"region key set mismatch; extra={extra} missing={missing}")
        checks = {
            "image_records": expected_images,
            "image_records_judgeable": expected_images_judgeable,
            "image_records_unjudgeable": expected_images - expected_images_judgeable,
            "partitions_present": expected_present,
            "partitions_judgeable": expected_judgeable,
            "partitions_insufficient": expected_insufficient,
            "partitions_out_of_range": expected_out_of_range,
            "partitions_unjudgeable": expected_insufficient + expected_out_of_range,
            "partition_records_total": expected_judgeable + expected_insufficient + expected_out_of_range,
            "recheck_true": expected_recheck,
            "recheck_false": expected_clear,
            "invalid_records_total": expected_invalid_records,
            "image_level_invalid_records": expected_image_invalid,
            "distribution_records": region_records,
            "effective_pixels": expected_effective,
        }
        for key, expected_value in checks.items():
            actual_value = int(summary[key])
            if actual_value != expected_value:
                raise VerifyError(f"summary.{key}: {actual_value} != {expected_value}")
        if int(summary["invalid_details_written"]) != min(
            expected_invalid_records, int(summary["invalid_detail_limit"])
        ):
            raise VerifyError("invalid detail written count mismatch")
        if int(summary["invalid_details_truncated"]) != max(
            0, expected_invalid_records - int(summary["invalid_detail_limit"])
        ):
            raise VerifyError("invalid detail truncated count mismatch")

    recheck_rows = tsv_rows(out / "recheck.tsv")
    daily_rows = tsv_rows(out / "daily_recheck.tsv")
    if args.max_images == 0:
        if len(recheck_rows) != expected_judgeable:
            raise VerifyError(f"recheck.tsv rows {len(recheck_rows)} != {expected_judgeable}")
        if len(daily_rows) != expected_recheck:
            raise VerifyError(f"daily_recheck.tsv rows {len(daily_rows)} != {expected_recheck}")
    for rows in (recheck_rows, daily_rows):
        previous_shed = None
        previous_score = math.inf
        for row in rows:
            shed = row[1]
            score = float(row[5])
            if shed == previous_shed and score > previous_score + 1e-12:
                raise VerifyError(f"score order inversion in shed {shed}")
            previous_shed = shed
            previous_score = score

    rows = tsv_rows(out / "unjudgeable.tsv")
    if len(rows) > int(summary["invalid_detail_limit"]):
        raise VerifyError("unjudgeable.tsv exceeds the fixed detail limit")
    expected_truncated = max(0, expected_invalid_records - int(summary["invalid_detail_limit"]))
    if args.max_images == 0 and expected_truncated != int(summary["invalid_details_truncated"]):
        raise VerifyError("truncated detail count mismatch")

    print(
        "VERIFY_OK "
        f"images={expected_images} regions={region_records} judgeable={expected_judgeable} "
        f"recheck={expected_recheck} invalid={expected_invalid_records} "
        f"dist_hash={summary['distribution_hash_hex']} "
        f"recheck_hash={summary['recheck_hash_hex']}"
    )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (VerifyError, OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
        print(f"VERIFY_FAIL {exc}", file=sys.stderr)
        raise SystemExit(1)
