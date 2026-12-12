#!/usr/bin/env python3
"""Generate deterministic SFT1 packet corpora and independent expectations.

The expected records are built from the stage model before packet scheduling.
They are not produced by the C++ rectifier.  This keeps the acceptance check
independent from the implementation under test.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import random
import struct
import zlib
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

MAGIC = b"SFT1"
VERSION = 1
HEADER_SIZE = 48
MAX_PACKET = 256 * 1024
MAX_PAYLOAD = MAX_PACKET - HEADER_SIZE
PACKET_STRUCT = struct.Struct("<4sBBHIQHHQIIQ")


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def append_utf8(cp: int, out: bytearray) -> None:
    if cp <= 0x7F:
        out.append(cp)
    elif cp <= 0x7FF:
        out.extend((0xC0 | (cp >> 6), 0x80 | (cp & 0x3F)))
    elif cp <= 0xFFFF:
        out.extend(
            (0xE0 | (cp >> 12), 0x80 | ((cp >> 6) & 0x3F), 0x80 | (cp & 0x3F))
        )
    else:
        out.extend(
            (
                0xF0 | (cp >> 18),
                0x80 | ((cp >> 12) & 0x3F),
                0x80 | ((cp >> 6) & 0x3F),
                0x80 | (cp & 0x3F),
            )
        )


def hex_value(c: str) -> int:
    if "0" <= c <= "9":
        return ord(c) - ord("0")
    if "a" <= c <= "f":
        return ord(c) - ord("a") + 10
    if "A" <= c <= "F":
        return ord(c) - ord("A") + 10
    return -1


def read_hex(text: str, begin: int, count: int) -> int | None:
    if begin + count > len(text):
        return None
    value = 0
    for i in range(count):
        digit = hex_value(text[begin + i])
        if digit < 0:
            return None
        value = (value << 4) | digit
    return value


def decode_escaped(raw: str) -> tuple[str, list[int]]:
    """Decode the protocol escapes and return invalid backslash positions."""
    out = bytearray()
    bad: list[int] = []

    def mark_bad(index: int) -> None:
        bad.append(len(raw[:index].encode("utf-8")))

    i = 0
    while i < len(raw):
        c = raw[i]
        if c != "\\":
            out.extend(c.encode("utf-8"))
            i += 1
            continue
        if i + 1 >= len(raw):
            mark_bad(i)
            out.append(ord("\\"))
            i += 1
            continue
        e = raw[i + 1]
        simple = {
            "\\": "\\",
            '"': '"',
            "/": "/",
            "b": "\b",
            "f": "\f",
            "n": "\n",
            "r": "\r",
            "t": "\t",
        }
        if e in simple:
            out.extend(simple[e].encode("utf-8"))
            i += 2
            continue
        if e == "u":
            cp = read_hex(raw, i + 2, 4)
            if cp is None:
                mark_bad(i)
                out.extend(raw[i : min(i + 6, len(raw))].encode("utf-8"))
                i += min(2, len(raw) - i)
                continue
            consumed = 6
            if 0xD800 <= cp <= 0xDBFF:
                low = read_hex(raw, i + 8, 4) if raw[i + 6 : i + 8] == "\\u" else None
                if low is not None and 0xDC00 <= low <= 0xDFFF:
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00)
                    consumed = 12
                else:
                    mark_bad(i)
                    out.extend(raw[i : i + 6].encode("utf-8"))
                    i += 6
                    continue
            elif 0xDC00 <= cp <= 0xDFFF:
                mark_bad(i)
                out.extend(raw[i : i + 6].encode("utf-8"))
                i += 6
                continue
            append_utf8(cp, out)
            i += consumed
            continue
        if e == "U":
            cp = read_hex(raw, i + 2, 8)
            if cp is None or cp > 0x10FFFF or 0xD800 <= cp <= 0xDFFF:
                mark_bad(i)
                out.extend(raw[i : min(i + 10, len(raw))].encode("utf-8"))
                i += min(2, len(raw) - i)
                continue
            append_utf8(cp, out)
            i += 10
            continue
        mark_bad(i)
        out.extend(raw[i : i + 2].encode("utf-8"))
        i += 2
    return out.decode("utf-8"), bad


@dataclass
class Span:
    start: int
    end: int
    name: str = ""


@dataclass
class StageBuilder:
    stage_id: int
    name_raw: str
    start_ns: int
    end_ns: int
    closed: bool = True
    content: bytearray = field(default_factory=bytearray)
    start_token: Span | None = None
    start_line: Span | None = None
    name_span: Span | None = None
    end_token: Span | None = None
    end_line: Span | None = None
    fields: list[dict[str, Any]] = field(default_factory=list)
    invalid_escape_logical: list[int] = field(default_factory=list)
    comment_spans: list[Span] = field(default_factory=list)

    @property
    def name(self) -> str:
        return decode_escaped(self.name_raw)[0]

    def add_begin(self) -> None:
        prefix = b'BEGIN name="'
        suffix = f'" time={self.start_ns}\n'.encode("ascii")
        raw_name = self.name_raw.encode("utf-8")
        line_start = len(self.content)
        self.content.extend(prefix)
        name_start = len(self.content)
        self.content.extend(raw_name)
        name_end = len(self.content)
        self.content.extend(suffix)
        line_end = len(self.content) - 1
        self.start_token = Span(line_start, line_start + 5, "BEGIN")
        self.start_line = Span(line_start, line_end, "BEGIN")
        self.name_span = Span(name_start, name_end, "name")

    def add_field(self, name_raw: str, value_raw: str, unit_raw: str = "m") -> None:
        prefix = b'FIELD name="'
        line_start = len(self.content)
        self.content.extend(prefix)
        name_start = len(self.content)
        self.content.extend(name_raw.encode("utf-8"))
        name_end = len(self.content)
        self.content.extend(b'" value="')
        value_start = len(self.content)
        self.content.extend(value_raw.encode("utf-8"))
        value_end = len(self.content)
        self.content.extend(b'" unit="')
        unit_start = len(self.content)
        self.content.extend(unit_raw.encode("utf-8"))
        unit_end = len(self.content)
        self.content.extend(b'"\n')
        line_end = len(self.content) - 1
        _, bad = decode_escaped(value_raw)
        self.invalid_escape_logical.extend(value_start + offset for offset in bad)
        _, bad_name = decode_escaped(name_raw)
        self.invalid_escape_logical.extend(name_start + offset for offset in bad_name)
        _, bad_unit = decode_escaped(unit_raw)
        self.invalid_escape_logical.extend(unit_start + offset for offset in bad_unit)
        self.fields.append(
            {
                "raw": Span(line_start, line_end, "raw"),
                "name": Span(name_start, name_end, "name"),
                "value": Span(value_start, value_end, "value"),
                "unit": Span(unit_start, unit_end, "unit"),
            }
        )

    def add_comment(self, text: str) -> Span:
        start = len(self.content)
        self.content.extend(("# " + text + "\n").encode("utf-8"))
        span = Span(start, len(self.content) - 1, "comment")
        self.comment_spans.append(span)
        return span

    def add_end(self) -> None:
        line_start = len(self.content)
        self.content.extend(f"END time={self.end_ns}\n".encode("ascii"))
        line_end = len(self.content) - 1
        self.end_token = Span(line_start, line_start + 3, "END")
        self.end_line = Span(line_start, line_end, "END")


@dataclass
class Segment:
    seq: int
    start: int
    end: int
    payload: bytes
    wire_payload_offset: int = 0
    packet_offset: int = 0
    capture_ns: int = 0

    @property
    def wire_end(self) -> int:
        return self.wire_payload_offset + len(self.payload)


@dataclass
class Packet:
    stage_id: int
    seq: int
    count: int
    capture_ns: int
    payload: bytes
    duplicate: bool = False
    wire_offset: int = 0

    def bytes(self, ordinal: int) -> bytes:
        size = HEADER_SIZE + len(self.payload)
        header = PACKET_STRUCT.pack(
            MAGIC,
            VERSION,
            0,
            HEADER_SIZE,
            size,
            self.stage_id,
            self.seq,
            self.count,
            self.capture_ns,
            len(self.payload),
            crc32(self.payload),
            ordinal,
        )
        return header + self.payload


@dataclass
class StageModel:
    builder: StageBuilder
    segment_count: int
    segments: list[Segment]
    missing_seq: int | None = None
    duplicate_seqs: list[int] = field(default_factory=list)
    status: str = "COMPLETE"
    packets: list[Packet] = field(default_factory=list)


def split_ranges(
    length: int, count: int, rng: random.Random, max_payload: int = MAX_PAYLOAD
) -> list[tuple[int, int]]:
    count = max(1, min(count, length, 24))
    if (length + count - 1) // count > max_payload:
        count = min(24, (length + max_payload - 1) // max_payload)
    if count == 1:
        return [(0, length)]
    ranges: list[tuple[int, int]] = []
    cursor = 0
    remaining = length
    for i in range(count - 1):
        remaining_segments = count - i
        ideal = remaining // remaining_segments
        jitter_span = max(1, ideal // 6)
        chunk = ideal + rng.randint(-jitter_span, jitter_span)
        lower = max(1, remaining - (remaining_segments - 1) * max_payload)
        upper = min(max_payload, remaining - (remaining_segments - 1))
        chunk = max(lower, min(upper, chunk))
        ranges.append((cursor, cursor + chunk))
        cursor += chunk
        remaining -= chunk
    if remaining <= 0 or remaining > max_payload:
        raise ValueError(f"cannot split final segment of {remaining} bytes")
    ranges.append((cursor, cursor + remaining))
    for begin, end in ranges:
        if end - begin > max_payload:
            raise ValueError(f"segment payload {end - begin} exceeds {max_payload}")
    return ranges


def make_name(index: int) -> tuple[str, str]:
    plain = f"阶段{index}-爬升"
    raw = f"阶段{index}-\\u722c\\u5347"
    if decode_escaped(raw)[0] != plain:
        raise AssertionError("stage-name escape model mismatch")
    return plain, raw


def make_value(index: int, rng: random.Random, invalid: bool = False) -> tuple[str, str]:
    if invalid:
        raw = f"异常\\q值-\\u6c49-{index}"
    else:
        raw = rng.choice(
            (
                f"正常\\n值-\\u7a33-{index}",
                f"高度\\t稳-{index}",
                f"原文\\\"引号\\\"-{index}",
                f"中文值-{index}",
            )
        )
    return decode_escaped(raw)[0], raw


def build_standard_stage(
    index: int,
    stage_id: int,
    start_ns: int,
    end_ns: int,
    rng: random.Random,
    pad_len: int,
    segment_count: int,
    anomaly: str,
) -> StageModel:
    _, name_raw = make_name(index)
    closed = anomaly != "unclosed" and anomaly != "missing_unclosed"
    builder = StageBuilder(stage_id, name_raw, start_ns, end_ns, closed=closed)
    builder.add_begin()
    field_count = 3 + (index % 4)
    for field_index in range(field_count):
        invalid = anomaly == "invalid_escape" and field_index == 1
        _, raw_value = make_value(index * 10 + field_index, rng, invalid=invalid)
        builder.add_field(f"字段{field_index}", raw_value, "米")
    if pad_len > 0:
        raw_padding = "遥测\\t" + "A" * pad_len
        builder.add_field("填充", raw_padding, "字节")
    if closed:
        builder.add_end()

    if (anomaly == "missing" or anomaly == "missing_unclosed") and len(builder.comment_spans) == 0:
        # Parser-side comparison for a gap is unambiguous when the missing
        # segment contains only a comment.  Other complete stages exercise
        # arbitrary splits through markers, UTF-8 and escapes.
        pass

    if anomaly == "missing" or anomaly == "missing_unclosed":
        # Rebuild the gap probe with a dedicated comment segment.
        closed_gap = anomaly == "missing"
        builder = StageBuilder(stage_id, name_raw, start_ns, end_ns, closed=closed_gap)
        builder.add_begin()
        comment = builder.add_comment(f"segment-{index:08d}-must-be-missing")
        if closed_gap:
            builder.add_end()
        count = 3 if closed_gap else 2
        if closed_gap:
            remaining = split_ranges(len(builder.content) - comment.end, count - 2, rng)
            ranges = [(0, comment.start), (comment.start, comment.end)]
            ranges.extend((comment.end + a, comment.end + b) for a, b in remaining)
        else:
            ranges = [(0, comment.start), (comment.start, comment.end)]
        missing_seq = 2
    else:
        ranges = split_ranges(len(builder.content), segment_count, rng)
        missing_seq = None

    segments: list[Segment] = []
    for seq, (begin, end) in enumerate(ranges, start=1):
        segments.append(Segment(seq, begin, end, bytes(builder.content[begin:end])))

    packets: list[Packet] = []
    duplicate_seqs: list[int] = []
    for segment in segments:
        if segment.seq == missing_seq:
            continue
        capture = start_ns + segment.seq * 1_000_000
        packets.append(Packet(stage_id, segment.seq, len(ranges), capture, segment.payload))
    if anomaly == "duplicate":
        duplicate_seqs = [1, min(2, len(segments))]
        duplicate_seqs = sorted(set(duplicate_seqs))

    if missing_seq is not None:
        status = "MISSING_SEGMENTS"
    elif not closed:
        status = "UNCLOSED"
    elif anomaly == "invalid_escape":
        status = "INVALID_ESCAPE"
    else:
        status = "COMPLETE"

    return StageModel(
        builder=builder,
        segment_count=len(ranges),
        segments=segments,
        missing_seq=missing_seq,
        duplicate_seqs=duplicate_seqs,
        status=status,
        packets=packets,
    )


def build_profile(
    target_bytes: int, stage_count: int, seed: int, include_packet_peak: bool
) -> list[StageModel]:
    rng = random.Random(seed)
    stage_models: list[StageModel] = []
    base_ns = 1_700_000_000_000_000_000
    # 24 chunks around 261.7 KiB keep the maximum wired packet at the
    # protocol's 256 KiB ceiling while still leaving room for the header.
    peak_cost = 6_280_000 if include_packet_peak else 0
    remaining = max(0, target_bytes - peak_cost)
    pad_len = max(0, remaining // max(1, stage_count) - 900)
    anomaly_cycle = 97

    for index in range(stage_count):
        stage_id = 100_000 + index
        start_ns = base_ns + index * 1_000_000_000
        end_ns = start_ns + 800_000_000
        anomaly = "complete"
        if index not in (0, 1, 2):
            if index % 97 == 17:
                anomaly = "missing"
            elif index % 101 == 19:
                anomaly = "unclosed"
            elif index % 103 == 23:
                anomaly = "invalid_escape"
            elif index % 89 == 11:
                anomaly = "duplicate"
            elif index % 131 == 31:
                anomaly = "missing_unclosed"
        segment_count = 1 + rng.randrange(24)
        if index == 0:
            segment_count = 1
        elif index == 1:
            segment_count = 24
        elif index == 2 and include_packet_peak:
            # Spread a nearly 5.9 MiB stage over 24 packets, each close to the
            # 256 KiB wire-packet ceiling.
            pad_len_peak = peak_cost - 2_000
            model = build_standard_stage(
                index,
                stage_id,
                start_ns,
                end_ns,
                rng,
                pad_len_peak,
                24,
                "complete",
            )
            stage_models.append(model)
            continue
        model = build_standard_stage(
            index,
            stage_id,
            start_ns,
            end_ns,
            rng,
            pad_len,
            segment_count,
            anomaly,
        )
        stage_models.append(model)
    return stage_models


def schedule_packets(models: list[StageModel], seed: int) -> list[Packet]:
    rng = random.Random(seed ^ 0x5A17)
    queues: list[list[Packet]] = []
    for model in models:
        queue = list(model.packets)
        rng.shuffle(queue)
        queues.append(queue)
    scheduled: list[Packet] = []
    active = [i for i, queue in enumerate(queues) if queue]
    while active:
        rng.shuffle(active)
        next_active: list[int] = []
        for index in active:
            queue = queues[index]
            if queue:
                scheduled.append(queue.pop())
            if queue:
                next_active.append(index)
        active = next_active

    # Duplicate packets are inserted after the first occurrence and away from
    # the original so duplicate suppression is exercised across interleaving.
    for model in models:
        for duplicate_seq in model.duplicate_seqs:
            original = next(
                (i for i, packet in enumerate(scheduled) if packet.stage_id == model.builder.stage_id and packet.seq == duplicate_seq and not packet.duplicate),
                None,
            )
            if original is None:
                continue
            source = scheduled[original]
            duplicate = Packet(
                source.stage_id,
                source.seq,
                source.count,
                source.capture_ns,
                source.payload,
                duplicate=True,
            )
            insert_at = rng.randint(original + 1, len(scheduled)) if original + 1 <= len(scheduled) else len(scheduled)
            scheduled.insert(insert_at, duplicate)
    return scheduled


def assign_wire_offsets(scheduled: list[Packet], models: list[StageModel]) -> None:
    offset = 0
    first_packet: dict[tuple[int, int], Packet] = {}
    for packet in scheduled:
        packet.wire_offset = offset
        offset += HEADER_SIZE + len(packet.payload)
        first_packet.setdefault((packet.stage_id, packet.seq), packet)
    by_stage: dict[int, StageModel] = {m.builder.stage_id: m for m in models}
    for model in models:
        model.packets = []
        for segment in model.segments:
            packet = first_packet.get((model.builder.stage_id, segment.seq))
            if packet is None:
                continue
            segment.packet_offset = packet.wire_offset
            segment.wire_payload_offset = packet.wire_offset + HEADER_SIZE
            segment.capture_ns = packet.capture_ns
            model.packets.append(packet)


def observed_position(builder: StageBuilder, model: StageModel, position: int) -> int | None:
    if model.missing_seq is None:
        return position
    missing = next(segment for segment in model.segments if segment.seq == model.missing_seq)
    if position < missing.start:
        return position
    if position >= missing.end:
        return position - (missing.end - missing.start)
    return None


def present_segments(model: StageModel) -> list[Segment]:
    return sorted(
        (segment for segment in model.segments if segment.seq != model.missing_seq),
        key=lambda segment: segment.seq,
    )


def logical_to_wire(model: StageModel, position: int) -> int:
    segments = present_segments(model)
    observed_cursor = 0
    for segment in segments:
        if observed_cursor <= position < observed_cursor + len(segment.payload):
            return segment.wire_payload_offset + (position - observed_cursor)
        observed_cursor += len(segment.payload)
    if not segments:
        return 0
    last = segments[-1]
    return last.wire_payload_offset + len(last.payload)


def make_span(model: StageModel, span: Span | None) -> dict[str, Any] | None:
    if span is None:
        return None
    begin = observed_position(model.builder, model, span.start)
    end = observed_position(model.builder, model, span.end)
    if begin is None or end is None or end <= begin:
        return {"valid": False, "logical_start": 0, "logical_end": 0, "wire_start": 0, "wire_end": 0}
    wire_start = logical_to_wire(model, begin)
    wire_end = logical_to_wire(model, end - 1) + 1
    return {
        "valid": True,
        "logical_start": begin,
        "logical_end": end,
        "wire_start": wire_start,
        "wire_end": wire_end,
    }


def marker(model: StageModel, token: Span | None, line: Span | None, time_ns: int) -> dict[str, Any]:
    return {
        "present": token is not None,
        "time_ns": time_ns if token is not None else 0,
        "token": make_span(model, token) if token else {"valid": False, "logical_start": 0, "logical_end": 0, "wire_start": 0, "wire_end": 0},
        "line": make_span(model, line) if line else {"valid": False, "logical_start": 0, "logical_end": 0, "wire_start": 0, "wire_end": 0},
    }


def first_wire(model: StageModel) -> int:
    segments = present_segments(model)
    return min((segment.wire_payload_offset for segment in segments), default=0)


def last_wire(model: StageModel) -> int:
    segments = present_segments(model)
    return max((segment.wire_end for segment in segments), default=0)


def deliverable_ns(model: StageModel) -> int:
    segments = present_segments(model)
    return max((segment.capture_ns for segment in segments), default=0)


def expected_record(model: StageModel) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    builder = model.builder
    missing = [] if model.missing_seq is None else [model.missing_seq]
    received = len(model.segments) - len(missing)
    has_all = not missing
    has_end = builder.end_token is not None
    invalid_count = len(builder.invalid_escape_logical) if model.status == "INVALID_ESCAPE" else 0
    fields: list[dict[str, Any]] = []
    if model.missing_seq is None:
        for source in builder.fields:
            name = decode_escaped(builder.content[source["name"].start : source["name"].end].decode("utf-8"))[0]
            value = decode_escaped(builder.content[source["value"].start : source["value"].end].decode("utf-8"))[0]
            unit = decode_escaped(builder.content[source["unit"].start : source["unit"].end].decode("utf-8"))[0]
            raw = builder.content[source["raw"].start : source["raw"].end].decode("utf-8")
            fields.append(
                {
                    "name": name,
                    "value": value,
                    "unit": unit,
                    "raw": raw,
                    "raw_span": make_span(model, source["raw"]),
                    "name_span": make_span(model, source["name"]),
                    "value_span": make_span(model, source["value"]),
                    "unit_span": make_span(model, source["unit"]),
                }
            )

    start_marker = marker(model, builder.start_token, builder.start_line, builder.start_ns if builder.start_token else 0)
    end_marker = marker(model, builder.end_token, builder.end_line, builder.end_ns if builder.end_token else 0)
    final_ns = deliverable_ns(model)
    record = {
        "stage_id": builder.stage_id,
        "stage_name": builder.name,
        "status": model.status,
        "complete": model.status == "COMPLETE",
        "has_all_segments": has_all,
        "has_end_marker": has_end,
        "has_illegal_escape": invalid_count > 0,
        "has_malformed_content": False,
        "has_conflicting_duplicate": False,
        "segment_count": model.segment_count,
        "received_segments": received,
        "missing_segments": missing,
        "duplicate_segments": len(model.duplicate_seqs),
        "invalid_escape_count": invalid_count,
        "missing_begin_marker": 0,
        "first_wire_offset": first_wire(model),
        "last_wire_offset": last_wire(model),
        "deliverable_at_ns": final_ns,
        "deliverable_at_wire_offset": last_wire(model),
        "time_range": {
            "start_ns": builder.start_ns if builder.start_token else first_wire(model),
            "end_ns": builder.end_ns if builder.end_token else final_ns,
        },
        "start_marker": start_marker,
        "end_marker": end_marker,
        "fields": fields,
    }

    findings: list[dict[str, Any]] = []
    if model.missing_seq is not None:
        segments = present_segments(model)
        offset = first_wire(model)
        first_seq = segments[0].seq if segments else 0
        for segment in segments:
            if segment.seq < model.missing_seq:
                offset = segment.wire_end
            else:
                if segment.seq > model.missing_seq and segment.seq == first_seq:
                    offset = segment.wire_payload_offset
                break
        findings.append(
            {
                "kind": "MISSING_SEGMENT",
                "stage_id": builder.stage_id,
                "segment_seq": model.missing_seq,
                "offset": offset,
                "logical_offset": 0,
                "detail": f"segment {model.missing_seq} of {model.segment_count} is absent",
            }
        )
    if not has_end:
        offset = first_wire(model)
        if builder.start_token is not None:
            token_span = make_span(model, builder.start_token)
            offset = token_span["wire_start"] if token_span and token_span["valid"] else offset
        findings.append(
            {
                "kind": "UNCLOSED_STAGE",
                "stage_id": builder.stage_id,
                "segment_seq": 0,
                "offset": offset,
                "logical_offset": 0,
                "detail": f"no END marker; detected at wire offset {last_wire(model)}",
            }
        )
    for bad in builder.invalid_escape_logical:
        observed = observed_position(builder, model, bad)
        if observed is None:
            continue
        findings.append(
            {
                "kind": "ILLEGAL_ESCAPE",
                "stage_id": builder.stage_id,
                "segment_seq": 0,
                "offset": logical_to_wire(model, observed),
                "logical_offset": observed,
                "detail": "invalid escape sequence in string value",
            }
        )
    findings.sort(key=lambda item: (item["offset"], item["kind"], item["stage_id"], item["segment_seq"]))
    return record, findings


def timeline_record(record: dict[str, Any]) -> dict[str, Any]:
    start = record["start_marker"]["token"]["wire_start"] if record["start_marker"]["present"] else record["first_wire_offset"]
    end = record["end_marker"]["token"]["wire_end"] if record["end_marker"]["present"] else record["deliverable_at_wire_offset"]
    return {
        "stage_id": record["stage_id"],
        "stage_name": record["stage_name"],
        "status": record["status"],
        "complete": record["complete"],
        "start_ns": record["time_range"]["start_ns"],
        "end_ns": record["time_range"]["end_ns"],
        "start_wire": start,
        "end_wire": end,
        "missing_segments": record["missing_segments"],
        "duplicate_segments": record["duplicate_segments"],
        "has_end_marker": record["has_end_marker"],
    }


def write_jsonl(path: Path, rows: list[dict[str, Any]]) -> None:
    with path.open("w", encoding="utf-8", newline="\n") as handle:
        for row in rows:
            handle.write(json.dumps(row, ensure_ascii=False, separators=(",", ":")))
            handle.write("\n")


def generate(profile: str, out_dir: Path) -> dict[str, Any]:
    settings = {
        "functional": (1_500_000, 48, 66_001, False),
        "min": (8 * 1024 * 1024, 500, 66_101, True),
        "mid": (28 * 1024 * 1024, 2000, 66_201, True),
        "max": (56 * 1024 * 1024, 4000, 66_301, True),
    }
    if profile not in settings:
        raise ValueError(f"unknown profile {profile}")
    target, stages, seed, peak = settings[profile]
    models = build_profile(target, stages, seed, peak)
    scheduled = schedule_packets(models, seed)
    assign_wire_offsets(scheduled, models)
    records = []
    findings = []
    for model in models:
        record, stage_findings = expected_record(model)
        records.append(record)
        findings.extend(stage_findings)
    records.sort(key=lambda item: (item["time_range"]["start_ns"], item["first_wire_offset"], item["stage_id"]))
    findings.sort(key=lambda item: (item["offset"], item["kind"], item["stage_id"], item["segment_seq"]))
    out_dir.mkdir(parents=True, exist_ok=True)
    stream_path = out_dir / "stream.sft"
    with stream_path.open("wb") as handle:
        for ordinal, packet in enumerate(scheduled):
            handle.write(packet.bytes(ordinal))
    write_jsonl(out_dir / "records.expected.jsonl", records)
    write_jsonl(out_dir / "findings.expected.jsonl", findings)
    write_jsonl(out_dir / "timeline.expected.jsonl", [timeline_record(row) for row in records])
    digest = hashlib.sha256(stream_path.read_bytes()).hexdigest()
    manifest = {
        "profile": profile,
        "seed": seed,
        "target_bytes": target,
        "stream_bytes": stream_path.stat().st_size,
        "packet_count": len(scheduled),
        "max_packet_bytes": max((HEADER_SIZE + len(packet.payload) for packet in scheduled), default=0),
        "max_segment_count": max((model.segment_count for model in models), default=0),
        "stage_count": len(models),
        "record_count": len(records),
        "finding_count": len(findings),
        "sha256": digest,
        "status_counts": {status: sum(1 for row in records if row["status"] == status) for status in ("COMPLETE", "MISSING_SEGMENTS", "UNCLOSED", "INVALID_ESCAPE", "MALFORMED")},
    }
    (out_dir / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile", choices=("functional", "min", "mid", "max"), required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    args = parser.parse_args()
    manifest = generate(args.profile, args.out_dir)
    print(json.dumps(manifest, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
