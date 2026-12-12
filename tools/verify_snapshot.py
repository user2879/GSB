#!/usr/bin/env python3
"""Independently verify a finalized dispatch snapshot against its inputs."""

from __future__ import annotations

import argparse
import csv
import json
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional


STATUS_NAMES = {0: "completed", 1: "aborted", 2: "not_started"}


@dataclass
class Notice:
    index: int
    source_line: int
    announce: int
    channel: int
    target_order: Optional[int] = None
    target_tag: Optional[int] = None
    truncate: Optional[int] = None
    outcome: str = ""


@dataclass
class ChannelCounts:
    completed: int = 0
    aborted: int = 0
    not_started: int = 0

    def add(self, status: str) -> None:
        setattr(self, status, getattr(self, status) + 1)


@dataclass
class Verification:
    instructions: int = 0
    notices: int = 0
    status_mismatches: int = 0
    cross_channel_misaborts: int = 0
    truncation_mismatches: int = 0
    missing_results: int = 0
    extra_results: int = 0
    channel_count_mismatches: int = 0
    abort_classification_mismatches: int = 0
    query_conflicts: int = 0
    query_results: int = 0
    applied_notices: int = 0
    errors: list[str] = field(default_factory=list)

    def all_zero(self) -> bool:
        return not any(
            (
                self.status_mismatches,
                self.cross_channel_misaborts,
                self.truncation_mismatches,
                self.missing_results,
                self.extra_results,
                self.channel_count_mismatches,
                self.abort_classification_mismatches,
                self.query_conflicts,
            )
        )

    def as_dict(self) -> dict:
        result = dict(self.__dict__)
        result["ok"] = self.all_zero()
        return result


def parse_payload_bytes(fields: list[str]) -> int:
    if len(fields) == 3:
        return 0
    token = fields[-1]
    if token in ("-", "_", ""):
        return 0
    if len(token) % 2:
        raise ValueError("odd payload hex length")
    int(token, 16)
    actual = len(token) // 2
    if len(fields) == 5 and int(fields[3]) != actual:
        raise ValueError("declared payload length mismatch")
    return actual


def parse_notice(path: Path, line_number: int, source_index: int, line: str) -> Notice:
    stripped = line.strip()
    notice = Notice(source_index, line_number, source_index + 1, 0)
    if "=" in stripped or ":" in stripped:
        for token in stripped.split():
            separator = "=" if "=" in token else ":"
            key, value = token.split(separator, 1)
            key = key.lower()
            if key in ("channel", "ch"):
                notice.channel = int(value)
            elif key in (
                "target_order",
                "order",
                "arrive_seq",
                "arrival_seq",
                "instruction_seq",
                "target",
            ):
                notice.target_order = int(value)
            elif key in ("target_tag", "tag", "label"):
                notice.target_tag = int(value)
            elif key in ("announce_seq", "notify_seq", "notification_seq"):
                notice.announce = int(value)
            elif key in (
                "truncate",
                "truncate_pos",
                "truncate_position",
                "cut",
                "cut_pos",
                "offset",
                "pos",
            ):
                notice.truncate = None if value in ("-", "_", "null", "missing") else int(value)
        return notice
    fields = stripped.split()
    if len(fields) not in (3, 4):
        raise ValueError("notice must have 3 or 4 fields")
    if len(fields) == 4:
        notice.announce = int(fields[0])
        fields = fields[1:]
    notice.channel = int(fields[0])
    notice.target_order = int(fields[1])
    notice.truncate = None if fields[2] in ("-", "_", "null", "missing") else int(fields[2])
    return notice


def load_notices(paths: list[Path]) -> list[Notice]:
    notices: list[Notice] = []
    for path in paths:
        with path.open("r", encoding="utf-8") as source:
            for line_number, line in enumerate(source, 1):
                if not line.strip() or line.lstrip().startswith("#"):
                    continue
                notices.append(parse_notice(path, line_number, len(notices), line))
    return notices


def scan_batch(
    path: Path,
    notices: list[Notice],
    sample_tags: set[int],
) -> tuple[int, int, bool, set[int], dict[int, tuple[int, int]], dict[int, int], dict[int, int], int]:
    target_orders = {n.target_order for n in notices if n.target_order is not None}
    target_tags = {n.target_tag for n in notices if n.target_tag is not None}
    target_meta: dict[int, tuple[int, int]] = {}
    tag_to_order: dict[int, int] = {}
    order_to_tag: dict[int, int] = {}
    present: set[int] = set()
    max_channel = -1
    declared_channels = 0
    count = 0
    first_tag = None
    last_tag = None
    with path.open("r", encoding="utf-8") as source:
        for line_number, line in enumerate(source, 1):
            stripped = line.strip()
            if not stripped:
                continue
            if stripped.startswith("#"):
                content = stripped[1:].strip().lower()
                for key in ("channels", "channel_count"):
                    if content.startswith(key):
                        rest = content[len(key) :].strip()
                        if rest.startswith(("=", ":")):
                            rest = rest[1:].strip()
                        if rest:
                            declared_channels = int(rest.split()[0])
                        break
                continue
            fields = stripped.split()
            try:
                channel = int(fields[0])
                tag = int(fields[1])
                int(fields[2])
                payload_bytes = parse_payload_bytes(fields)
            except (ValueError, IndexError) as exc:
                raise ValueError(f"batch {path}:{line_number}: {exc}") from exc
            count += 1
            present.add(channel)
            max_channel = max(max_channel, channel)
            if first_tag is None:
                first_tag = tag
            last_tag = tag
            if count in target_orders:
                target_meta[count] = (channel, payload_bytes)
            if tag in target_tags:
                tag_to_order[tag] = count
            if tag in sample_tags:
                order_to_tag[count] = tag
    channel_count = declared_channels if declared_channels else max_channel + 1
    if first_tag is not None:
        sample_tags.add(first_tag)
        sample_tags.add(last_tag)
    return (
        count,
        channel_count,
        bool(declared_channels),
        present,
        target_meta,
        tag_to_order,
        order_to_tag,
       1 if first_tag is not None else 0,
    )


def resolve_notices(
    notices: list[Notice],
    channel_count: int,
    declared: bool,
    present: set[int],
    target_meta: dict[int, tuple[int, int]],
    tag_to_order: dict[int, int],
    verification: Verification,
) -> dict[int, tuple[int, int]]:
    channel_present = set(range(channel_count)) if declared else present
    cuts: dict[int, tuple[int, int]] = {}
    for notice in sorted(notices, key=lambda item: (item.announce, item.index)):
        if notice.channel >= channel_count or notice.channel not in channel_present:
            notice.outcome = "UNKNOWN_CHANNEL"
            continue
        target_order = notice.target_order
        if target_order is None and notice.target_tag is not None:
            target_order = tag_to_order.get(notice.target_tag)
        if target_order is None:
            notice.outcome = "TARGET_MISSING"
            continue
        if target_order == 0 or target_order not in target_meta:
            notice.outcome = "TARGET_NOT_FOUND"
            continue
        target_channel, target_bytes = target_meta[target_order]
        if target_channel != notice.channel:
            notice.outcome = "TARGET_ORDER_ON_OTHER_CHANNEL"
            continue
        if notice.truncate is None:
            notice.outcome = "TRUNCATE_POSITION_MISSING"
            continue
        if notice.truncate > target_bytes or notice.truncate >= 0xFFFFFFFF:
            notice.outcome = "TRUNCATE_POSITION_OUT_OF_RANGE"
            continue
        if notice.channel in cuts:
            notice.outcome = "SUPERSEDED"
            continue
        cuts[notice.channel] = (target_order, notice.truncate)
        notice.outcome = "APPLIED"
        verification.applied_notices += 1
    return cuts


def expected_status(cuts: dict[int, tuple[int, int]], channel: int, order: int) -> tuple[str, Optional[int]]:
    cut = cuts.get(channel)
    if cut is None:
        return "completed", None
    target_order, truncate = cut
    if order < target_order:
        return "completed", None
    if order == target_order:
        return "aborted", truncate
    return "not_started", None


def verify_results(
    snapshot: Path,
    instructions: int,
    channel_count: int,
    cuts: dict[int, tuple[int, int]],
    sample_tags: set[int],
    verification: Verification,
) -> tuple[
    dict[int, ChannelCounts],
    dict[int, ChannelCounts],
    dict[int, tuple[int, str, Optional[int]]],
    set[int],
]:
    expected_counts = [ChannelCounts() for _ in range(channel_count)]
    actual_counts = [ChannelCounts() for _ in range(channel_count)]
    unobserved_tags = set(sample_tags)
    sample_results: dict[int, tuple[int, str, Optional[int]]] = {}
    rows = 0
    with (snapshot / "results.tsv").open("r", encoding="utf-8", newline="") as source:
        reader = csv.DictReader(source, delimiter="\t")
        required = {"order", "tag", "channel", "status", "truncate_pos"}
        if not reader.fieldnames or not required.issubset(reader.fieldnames):
            raise ValueError("results.tsv has an unexpected header")
        for row in reader:
            rows += 1
            order = int(row["order"])
            tag = int(row["tag"])
            channel = int(row["channel"])
            if order != rows:
                verification.errors.append(f"result order discontinuity at row {rows}: {order}")
            if channel >= channel_count:
                verification.status_mismatches += 1
                continue
            status, truncate = expected_status(cuts, channel, order)
            actual_status = row["status"]
            actual_truncate = None if row["truncate_pos"] == "-" else int(row["truncate_pos"])
            expected_counts[channel].add(status)
            if actual_status not in ("completed", "aborted", "not_started"):
                verification.status_mismatches += 1
            else:
                actual_counts[channel].add(actual_status)
            if actual_status != status:
                verification.status_mismatches += 1
                if actual_status in ("aborted", "not_started") and status == "completed":
                    verification.cross_channel_misaborts += 1
            if truncate != actual_truncate:
                verification.truncation_mismatches += 1
            if tag in unobserved_tags:
                sample_results[tag] = (channel, actual_status, actual_truncate)
                unobserved_tags.remove(tag)
    verification.instructions = instructions
    if rows < instructions:
        verification.missing_results = instructions - rows
    elif rows > instructions:
        verification.extra_results = rows - instructions
    return (
        {channel: expected_counts[channel] for channel in range(channel_count)},
        {channel: actual_counts[channel] for channel in range(channel_count)},
        sample_results,
        unobserved_tags,
    )


def verify_channel_file(
    snapshot: Path,
    expected: dict[int, ChannelCounts],
    verification: Verification,
) -> None:
    with (snapshot / "channels.tsv").open("r", encoding="utf-8", newline="") as source:
        reader = csv.DictReader(source, delimiter="\t")
        for row in reader:
            channel = int(row["channel"])
            wanted = expected.get(channel)
            if wanted is None:
                verification.channel_count_mismatches += 1
                continue
            actual = (
                int(row["completed"]),
                int(row["aborted"]),
                int(row["not_started"]),
            )
            if actual != (wanted.completed, wanted.aborted, wanted.not_started):
                verification.channel_count_mismatches += 1


def verify_abort_file(snapshot: Path, notices: list[Notice], verification: Verification) -> None:
    with (snapshot / "aborts.tsv").open("r", encoding="utf-8", newline="") as source:
        reader = csv.DictReader(source, delimiter="\t")
        rows = list(reader)
    if len(rows) != len(notices):
        verification.abort_classification_mismatches += abs(len(rows) - len(notices))
    for index, (row, notice) in enumerate(zip(rows, notices)):
        if int(row["notice_index"]) != index or row["outcome"] != notice.outcome:
            verification.abort_classification_mismatches += 1


def verify_queries(
    gsbk: Path,
    snapshot: Path,
    sample_results: dict[int, tuple[int, str, Optional[int]]],
    unregistered_tags: set[int],
    verification: Verification,
) -> None:
    queries = dict(sample_results)
    all_queries: dict[int, Optional[tuple[int, str, Optional[int]]]] = dict(queries)
    for tag in unregistered_tags:
        all_queries[tag] = None
    if all_queries:
        candidate = max(all_queries) + 1_000_003
        if candidate > 0xFFFFFFFFFFFFFFFF:
            candidate = 0
        while candidate in all_queries:
            candidate += 1
        all_queries[candidate] = None
    for tag, expected in all_queries.items():
        process = subprocess.run(
            [str(gsbk), "query", "--out", str(snapshot), "--tag", str(tag)],
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        verification.query_results += 1
        if process.returncode != 0:
            verification.query_conflicts += 1
            verification.errors.append(f"query {tag} failed: {process.stderr.strip()}")
            continue
        try:
            response = json.loads(process.stdout)
        except json.JSONDecodeError:
            verification.query_conflicts += 1
            continue
        if expected is None:
            if response.get("registered") is not False or response.get("conclusion") != "NOT_REGISTERED":
                verification.query_conflicts += 1
            continue
        channel, status, truncate = expected
        if (
            response.get("registered") is not True
            or response.get("channel") != channel
            or response.get("status") != status
            or response.get("truncate_pos") != truncate
        ):
            verification.query_conflicts += 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--snapshot", type=Path, required=True)
    parser.add_argument("--batch", type=Path, required=True)
    parser.add_argument("--notices", type=Path, action="append", default=[])
    parser.add_argument("--gsbk", type=Path, default=Path("build/gsbk"))
    parser.add_argument("--example-tag", type=int, action="append", default=[])
    parser.add_argument("--report", type=Path)
    parser.add_argument("--skip-queries", action="store_true")
    args = parser.parse_args()

    verification = Verification()
    try:
        notices = load_notices(args.notices)
        verification.notices = len(notices)
        sample_tags = set(args.example_tag)
        (
            count,
            channel_count,
            declared,
            present,
            target_meta,
            tag_to_order,
            _,
            _,
        ) = scan_batch(args.batch, notices, sample_tags)
        cuts = resolve_notices(
            notices,
            channel_count,
            declared,
            present,
            target_meta,
            tag_to_order,
            verification,
        )
        expected, actual, sample_results, unregistered_tags = verify_results(
            args.snapshot, count, channel_count, cuts, sample_tags, verification
        )
        verify_channel_file(args.snapshot, expected, verification)
        verify_abort_file(args.snapshot, notices, verification)
        if not args.skip_queries and args.gsbk.exists() and sample_results:
            verify_queries(
                args.gsbk,
                args.snapshot,
                sample_results,
                unregistered_tags,
                verification,
            )
    except Exception as exc:  # Keep the verification report useful on corrupt input.
        verification.errors.append(str(exc))
        verification.status_mismatches += 1

    report = json.dumps(verification.as_dict(), ensure_ascii=False, indent=2)
    if args.report:
        args.report.write_text(report + "\n", encoding="utf-8")
    print(report)
    return 0 if verification.all_zero() else 1


if __name__ == "__main__":
    raise SystemExit(main())
