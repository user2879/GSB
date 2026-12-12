#!/usr/bin/env python3
"""Deterministic RailReveal/1 corpus and independent expected ledger.

The generator never links to or invokes the C++ kernel.  It renders a byte
stream in the documented RailReveal/1 dialect and independently settles the
same arrival sequence into the checklist used by tools/acceptance.py.
"""

from __future__ import annotations

import argparse
import json
import os
import random
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

MIB = 1024 * 1024

LINES = [
    "京沪线", "京广线", "京哈线", "陇海线", "兰新线",
    "成昆线", "沪昆线", "京九线", "胶济线", "宁杭线",
]
STATIONS = [
    "北京西", "北京南", "廊坊", "天津西", "天津", "沧州", "德州", "济南西",
    "徐州东", "郑州东", "石家庄", "保定东", "唐山", "秦皇岛", "山海关",
    "沈阳北", "长春西", "哈尔滨西", "洛阳龙门", "西安北", "兰州西",
    "乌鲁木齐", "成都东", "昆明南", "上海虹桥", "杭州东", "南昌西", "赣州西",
    "济南", "青岛", "南京南", "合肥南", "武汉", "长沙南", "贵阳北", "重庆西",
]
REASONS = ["线路施工", "接触网检修", "钢轨更换", "道岔整治", "信号设备改造", "桥隧检查"]
NOTE_WORDS = [
    "出库前核对限速", "司机按调度命令执行", "遇异常立即停车并报告",
    "区段运行注意瞭望", "施工完毕后按调度通知恢复", "多字节站名与转义记录",
    "降雨期间加强确认", "夜间作业按防护信号执行",
]


def utf8_len(text: str) -> int:
    return len(text.encode("utf-8"))


def esc(text: str, *, unicode_escape: bool = False) -> str:
    """Encode a logical field value using RailReveal/1 backslash escapes."""
    out: List[str] = []
    for ch in text:
        if ch == "\\":
            out.append("\\\\")
        elif ch == "|":
            out.append("\\|")
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif unicode_escape and ord(ch) > 127:
            code = ord(ch)
            if code <= 0xFFFF:
                out.append(f"\\u{code:04x}")
            else:
                code -= 0x10000
                high = 0xD800 + (code >> 10)
                low = 0xDC00 + (code & 0x3FF)
                out.append(f"\\u{high:04x}\\u{low:04x}")
        else:
            out.append(ch)
    return "".join(out)


def canonical(text: str) -> str:
    """Python mirror of railrect::normalizeChineseText for generated values."""
    text = text.strip()
    chars: List[str] = []
    previous_space = True
    for ch in text:
        cp = ord(ch)
        if 0xFF01 <= cp <= 0xFF5E:
            ch = chr(cp - 0xFEE0)
            cp = ord(ch)
        elif cp == 0x3000:
            ch = " "
            cp = 32
        if ch in " \t\n\r\v\f" or cp in (0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005,
                                          0x2006, 0x2007, 0x2008, 0x2009, 0x200A, 0x2028,
                                          0x2029, 0x202F, 0x205F, 0x3000):
            if not previous_space:
                chars.append(" ")
            previous_space = True
        else:
            chars.append(ch)
            previous_space = False
    return "".join(chars).strip()


def mileage(km: int, m: int = 0) -> str:
    return f"K{km:03d}+{m:03d}" if m else f"K{km:03d}+000"


@dataclass
class SectionSpec:
    section_id: str
    line: str
    frm: str
    to: str
    start_m: int
    end_m: int
    speed: Optional[int] = None
    raw_start: Optional[str] = None
    raw_end: Optional[str] = None
    escape_names: bool = False

    def render(self) -> str:
        line = esc(self.line, unicode_escape=self.escape_names)
        frm = esc(self.frm, unicode_escape=self.escape_names)
        to = esc(self.to, unicode_escape=self.escape_names)
        start = self.raw_start or mileage(self.start_m // 1000, self.start_m % 1000)
        end = self.raw_end or mileage(self.end_m // 1000, self.end_m % 1000)
        speed = f"|SPEED={self.speed}" if self.speed is not None else ""
        return (f"SECTION|ID={self.section_id}|LINE={line}|FROM={frm}|TO={to}"
                f"|START={start}|END={end}{speed}\n")

    def to_expected(self) -> Dict[str, Any]:
        return {
            "section_id": self.section_id,
            "line": canonical(self.line),
            "from_station": canonical(self.frm),
            "to_station": canonical(self.to),
            "start_m": self.start_m,
            "end_m": self.end_m,
            "speed_kmh": self.speed,
            "offset": self.offset,
        }


@dataclass
class BlockSpec:
    block_id: str
    line: str
    frm: str
    to: str
    start_m: int
    end_m: int
    reason: str
    raw_start: Optional[str] = None
    raw_end: Optional[str] = None

    def render(self) -> str:
        start = self.raw_start or mileage(self.start_m // 1000, self.start_m % 1000)
        end = self.raw_end or mileage(self.end_m // 1000, self.end_m % 1000)
        return (f"BLOCK|ID={self.block_id}|LINE={esc(self.line)}|FROM={esc(self.frm)}"
                f"|TO={esc(self.to)}|START={start}|END={end}|REASON={esc(self.reason)}\n")

    def to_expected(self) -> Dict[str, Any]:
        return {
            "block_id": self.block_id,
            "line": canonical(self.line),
            "from_station": canonical(self.frm),
            "to_station": canonical(self.to),
            "start_m": self.start_m,
            "end_m": self.end_m,
            "reason": canonical(self.reason),
        }


@dataclass
class EventSpec:
    seq: int
    op: str
    target: str
    field: Optional[str] = None
    value: Optional[str] = None
    section_id: Optional[str] = None
    raw_value: Optional[str] = None
    escape_value: bool = False
    offset: int = 0

    def render(self) -> str:
        parts = ["EVENT", f"SEQ={self.seq}", f"OP={self.op}", f"TARGET={self.target}"]
        if self.section_id is not None:
            parts.append(f"SECTION={self.section_id}")
        if self.field is not None:
            parts.append(f"FIELD={self.field}")
        if self.value is not None or self.raw_value is not None:
            value = self.raw_value if self.raw_value is not None else esc(
                self.value or "", unicode_escape=self.escape_value)
            parts.append(f"VALUE={value}")
        return "|".join(parts) + "\n"


@dataclass
class CommandSpec:
    command_id: str
    kind: str = "REVEAL"
    category: Optional[str] = None
    speed: Optional[int] = None
    header_extra: str = ""
    lines: List[str] = field(default_factory=list)
    note: Optional[str] = None
    note_escape: bool = False
    note_raw: Optional[str] = None
    has_end: bool = True
    end_id: Optional[str] = None
    expected_status: str = "OK"
    expected_disposition: Optional[str] = None
    expected_effective: Optional[bool] = None
    expected_manual: Optional[bool] = None
    expected_category: Optional[str] = None
    expected_speed: Optional[int] = None
    expected_note: Optional[str] = None
    expected_sections: Optional[List[SectionSpec]] = None
    expected_blocks: Optional[List[BlockSpec]] = None
    expected_findings: List[Dict[str, Any]] = field(default_factory=list)
    # Settlement side effects are applied by IndependentLedger.
    events: List[EventSpec] = field(default_factory=list)
    role: str = "regular"

    def render(self) -> str:
        category = self.category or ""
        speed = f"|SPEED={self.speed}" if self.speed is not None else ""
        header = f"@RR1|ID={self.command_id}|KIND={self.kind}"
        if category:
            header += f"|CATEGORY={category}"
        header += speed + self.header_extra + "\n"
        body = "".join(self.lines)
        if self.note_raw is not None:
            body += f"NOTE|TEXT={self.note_raw}\n"
        elif self.note is not None:
            body += f"NOTE|TEXT={esc(self.note, unicode_escape=self.note_escape)}\n"
        if self.has_end:
            body += f"@END|ID={self.end_id or self.command_id}\n"
        return header + body


class StreamBuilder:
    def __init__(self) -> None:
        self.parts: List[bytes] = []
        self.size = 0
        self.command_spans: List[Dict[str, Any]] = []

    def add_command(self, spec: CommandSpec) -> Dict[str, Any]:
        text = spec.render()
        data = text.encode("utf-8")
        start = self.size
        self.parts.append(data)
        self.size += len(data)
        span = {
            "command_id": spec.command_id,
            "seq": len(self.command_spans) + 1,
            "start_offset": start,
            "end_offset": self.size,
            "byte_length": len(data),
        }
        self.command_spans.append(span)
        return span

    def bytes(self) -> bytes:
        return b"".join(self.parts)


class IndependentLedger:
    """A separate Python settlement model used only to author expectations."""

    def __init__(self) -> None:
        self.rows: List[Dict[str, Any]] = []
        self.latest: Dict[str, int] = {}

    def snapshot_reveal(self, spec: CommandSpec, seq: int, start: int, end: int) -> Dict[str, Any]:
        sections = [s.to_expected() for s in (spec.expected_sections or [])]
        blocks = [b.to_expected() for b in (spec.expected_blocks or [])]
        if spec.expected_category is not None:
            category = spec.expected_category
        elif spec.category:
            category = spec.category
        elif sections and blocks:
            category = "SPEED_BLOCK"
        elif sections:
            category = "SPEED_LIMIT"
        elif blocks:
            category = "BLOCKADE"
        else:
            category = "HEADER_ONLY"
        speed = spec.expected_speed if spec.expected_speed is not None else spec.speed
        note = canonical(spec.expected_note if spec.expected_note is not None else (spec.note or ""))
        return {
            "seq": seq,
            "command_id": spec.command_id,
            "kind": spec.kind,
            "category": category,
            "status": spec.expected_status,
            "disposition": spec.expected_disposition or ("EFFECTIVE" if sections or blocks or spec.speed is not None else "HEADER_ONLY_EFFECTIVE"),
            "effective": spec.expected_effective if spec.expected_effective is not None else True,
            "needs_manual_review": bool(spec.expected_manual),
            "start_offset": start,
            "end_offset": end,
            "error_offset": next((f["offset"] for f in spec.expected_findings if f.get("offset") is not None), None),
            "speed_kmh": speed,
            "note": note,
            "revision": 0,
            "final_source_seq": 0,
            "sections": sections,
            "block_intervals": blocks,
            "events": [],
            "findings": [dict(f) for f in spec.expected_findings],
            "_spec_role": spec.role,
        }

    def add(self, spec: CommandSpec, span: Dict[str, Any]) -> Dict[str, Any]:
        seq = span["seq"]
        start = span["start_offset"]
        end = span["end_offset"]
        if spec.expected_status != "OK":
            row = self.snapshot_reveal(spec, seq, start, end)
            row["disposition"] = spec.expected_disposition or f"MANUAL_REVIEW_{spec.expected_status}"
            row["effective"] = False
            row["needs_manual_review"] = True
            self.rows.append(row)
            return row

        if spec.kind == "REVEAL":
            row = self.snapshot_reveal(spec, seq, start, end)
            if spec.command_id in self.latest:
                old = self.rows[self.latest[spec.command_id]]
                old["effective"] = False
                old["disposition"] = ("SUPERSEDED_AFTER_REVOCATION"
                                      if old["disposition"] == "REVOKED"
                                      else "SUPERSEDED_BY_DUPLICATE")
            self.latest[spec.command_id] = len(self.rows)
            row["effective"] = True
            if row["category"] == "HEADER_ONLY" and not row["sections"] and not row["block_intervals"]:
                row["disposition"] = "HEADER_ONLY_EFFECTIVE"
            else:
                row["disposition"] = "EFFECTIVE"
            self.rows.append(row)
        else:
            row = {
                "seq": seq,
                "command_id": spec.command_id,
                "kind": spec.kind,
                "category": spec.category or spec.kind,
                "status": "OK",
                "disposition": "CORRECTION_APPLIED" if spec.kind == "CORRECTION" else "REVOCATION_APPLIED",
                "effective": False,
                "needs_manual_review": False,
                "start_offset": start,
                "end_offset": end,
                "error_offset": None,
                "speed_kmh": None,
                "note": "",
                "revision": 0,
                "final_source_seq": 0,
                "sections": [],
                "block_intervals": [],
                "events": [],
                "findings": [],
                "_spec_role": spec.role,
            }
            self.rows.append(row)

        target_row = None
        if spec.kind in ("CORRECTION", "CANCELLATION"):
            all_applied = True
            event_objs: List[Dict[str, Any]] = []
            for ev in spec.events:
                target_id = ev.target or spec.command_id
                target_idx = self.latest.get(target_id)
                applied = target_idx is not None
                message = "" if applied else f"target command not found: {target_id}"
                event_objs.append({
                    "seq": ev.seq, "op": ev.op, "target": target_id,
                    "section_id": ev.section_id or "", "field": (ev.field or "").lower(),
                "value": canonical(ev.value or (ev.raw_value or "")),
                    "offset": ev.offset, "applied": applied, "message": message,
                })
                if not applied:
                    all_applied = False
                    continue
                target_row = self.rows[target_idx]
                if ev.op.upper() == "REVOKE":
                    target_row["effective"] = False
                    target_row["disposition"] = "REVOKED"
                    target_row["revision"] += 1
                    target_row["final_source_seq"] = seq
                elif ev.op.upper() == "CORRECT":
                    applied = self.apply_correction(target_row, ev, row)
                    event_objs[-1]["applied"] = applied
                    event_objs[-1]["message"] = "" if applied else (
                        "correction value or target element is invalid")
                    if not applied:
                        all_applied = False
                else:
                    applied = False
                    all_applied = False
                    event_objs[-1]["applied"] = False
                    event_objs[-1]["message"] = f"unknown event operation: {ev.op}"
            row["events"] = event_objs
            row["disposition"] = ("CORRECTION_APPLIED" if spec.kind == "CORRECTION"
                                 else "REVOCATION_APPLIED") if all_applied else (
                "CORRECTION_TARGET_MISSING" if spec.kind == "CORRECTION"
                else "REVOCATION_TARGET_MISSING")
            row["needs_manual_review"] = not all_applied
        return row

    @staticmethod
    def apply_correction(target: Dict[str, Any], ev: EventSpec,
                         wrapper: Dict[str, Any]) -> bool:
        field = (ev.field or "").lower()
        value = canonical(ev.value or (ev.raw_value or ""))
        if field in ("speed_kmh", "speed"):
            try:
                speed = int(value)
            except ValueError:
                return False
            if speed < 0 or speed > 1000:
                return False
            target["speed_kmh"] = speed
            for section in target["sections"]:
                section["speed_kmh"] = speed
        elif field == "category":
            target["category"] = value
        elif field in ("note", "remark"):
            target["note"] = value
        elif field in ("start_m", "start", "end_m", "end", "line", "from_station", "from",
                        "to_station", "to"):
            selected: List[Dict[str, Any]] = []
            if ev.section_id:
                selected = [x for x in target["sections"] if x["section_id"] == ev.section_id]
                selected += [x for x in target["block_intervals"] if x["block_id"] == ev.section_id]
                if not selected:
                    return False
            else:
                selected = target["sections"] + target["block_intervals"]
            if field in ("start_m", "start", "end_m", "end"):
                try:
                    meters = parse_mileage(value)
                except (ValueError, IndexError):
                    return False
                key = "start_m" if field in ("start_m", "start") else "end_m"
                for item in selected:
                    item[key] = meters
            elif field == "line":
                for item in selected:
                    item["line"] = value
            elif field in ("from_station", "from"):
                for item in selected:
                    item["from_station"] = value
            else:
                for item in selected:
                    item["to_station"] = value
        else:
            return False
        target["revision"] += 1
        target["final_source_seq"] = wrapper["seq"]
        return True


def parse_mileage(text: str) -> int:
    text = canonical(text).lower()
    if text.endswith("m"):
        text = text[:-1].strip()
    if "+" in text:
        km, meter = text.split("+", 1)
        return int(km[1:] if km.startswith("k") else km) * 1000 + int(meter)
    if text.startswith("k"):
        return int(text[1:]) * 1000
    return int(text)


def finding(category: str, offset: int, line_start: int, message: str = "") -> Dict[str, Any]:
    return {"category": category, "message": message, "offset": offset, "line_start": line_start}


def offset_of_line(stream_builder: StreamBuilder, marker_prefix: bytes) -> int:
    data = stream_builder.bytes()
    pos = data.find(marker_prefix)
    if pos < 0:
        raise RuntimeError(f"missing marker {marker_prefix!r}")
    return pos


def make_bulk_command(index: int, rng: random.Random, note_bytes: int,
                      total_commands: int) -> CommandSpec:
    command_id = f"RV-{index:04d}"
    line_name = LINES[index % len(LINES)]
    from_station = STATIONS[index % len(STATIONS)]
    to_station = STATIONS[(index * 7 + 3) % len(STATIONS)]
    km0 = 20 + (index % 180)
    start_m = km0 * 1000 + (index % 5) * 200
    end_m = start_m + 1200 + (index % 9) * 700
    speed = [45, 60, 80, 90, 120, 160][index % 6]
    has_section = index % 17 != 0
    has_block = index % 11 == 0
    sections: List[SectionSpec] = []
    blocks: List[BlockSpec] = []
    lines: List[str] = []
    if has_section:
        sec = SectionSpec(f"S{index}", line_name, from_station, to_station,
                          start_m, end_m, speed, escape_names=(index % 13 == 0))
        sections.append(sec)
        lines.append(sec.render())
    if has_block:
        bkm = (end_m // 1000) + 1
        block = BlockSpec(f"B{index}", line_name, to_station,
                           STATIONS[(index + 11) % len(STATIONS)],
                           bkm * 1000, bkm * 1000 + 1500 + (index % 4) * 500,
                           REASONS[index % len(REASONS)])
        blocks.append(block)
        lines.append(block.render())
    note_prefix = f"当班揭示 {command_id} {NOTE_WORDS[index % len(NOTE_WORDS)]}；"
    note = set_bulk_note_text(command_id, index, note_bytes, note_prefix)
    expected_note = canonical(note)
    category = None
    if has_section and has_block:
        category = "SPEED_BLOCK"
    elif has_section:
        category = "SPEED_LIMIT"
    elif has_block:
        category = "BLOCKADE"
    else:
        category = "HEADER_ONLY"
    return CommandSpec(
        command_id=command_id, kind="REVEAL", category=category, speed=speed if has_section else None,
        lines=lines, note=note, expected_note=expected_note,
        expected_sections=sections, expected_blocks=blocks,
        expected_category=category, expected_speed=speed if has_section else None,
        role="bulk",
    )


def set_bulk_note_text(command_id: str, index: int, note_bytes: int,
                       note_prefix: Optional[str] = None) -> str:
    if note_prefix is None:
        note_prefix = f"当班揭示 {command_id} {NOTE_WORDS[index % len(NOTE_WORDS)]}；"
    prefix_bytes = utf8_len(note_prefix)
    pad_len = max(0, note_bytes - prefix_bytes)
    pad_alphabet = "0123456789ABCDEFGHJKLMNPQRSTUVWXYZ"
    padding = (pad_alphabet * ((pad_len // len(pad_alphabet)) + 1))[:pad_len]
    note = note_prefix + padding
    if utf8_len(note) != note_bytes:
        raise RuntimeError(f"bulk note budget mismatch {utf8_len(note)} != {note_bytes}")
    return note


def build_functional() -> Tuple[List[CommandSpec], Dict[str, Any]]:
    specs: List[CommandSpec] = []

    # 1. Canonical mixed Chinese / Unicode escapes / surrogate pair station.
    s1 = SectionSpec("S1", "京沪线", "北京西", "廊坊", 102300, 105800, 120, escape_names=True)
    specs.append(CommandSpec(
        "F-001", category="SPEED_LIMIT", speed=120, lines=[s1.render()],
        note="跨块中文备注与代理对🚆", note_escape=True,
        expected_sections=[s1], expected_note="跨块中文备注与代理对🚆",
        role="unicode",
    ))

    # 2. Escaped pipe in blockade reason and escaped backslash/pipe in note.
    s2 = SectionSpec("S2", "京广线", "北京西", "石家庄", 200000, 204000, 80,
                     escape_names=True)
    b2 = BlockSpec("B2", "京广线", "石家庄", "保定东", 205000, 208000, "道岔|检修")
    specs.append(CommandSpec(
        "F-002", category="SPEED_BLOCK", speed=80, lines=[s2.render(), b2.render()],
        note="反斜杠\\与竖线|转义",
        expected_sections=[s2], expected_blocks=[b2],
        expected_note="反斜杠\\与竖线|转义", role="escapes",
    ))

    # 3. Six-event correction chain on one command.
    base6 = SectionSpec("S6", "京哈线", "沈阳北", "长春西", 300000, 306000, 120)
    specs.append(CommandSpec("F-006", category="SPEED_LIMIT", speed=120,
                             lines=[base6.render()], note="六次更正前",
                             expected_sections=[base6], expected_note="六次更正前",
                             role="correct6-target"))
    events6 = [
        EventSpec(1, "CORRECT", "F-006", "SPEED_KMH", "45"),
        EventSpec(2, "CORRECT", "F-006", "FROM", section_id="S6", value="新沈阳北"),
        EventSpec(3, "CORRECT", "F-006", "TO", section_id="S6", value="新长春西"),
        EventSpec(4, "CORRECT", "F-006", "START_M", "K310+000"),
        EventSpec(5, "CORRECT", "F-006", "END_M", "K312+500"),
        EventSpec(6, "CORRECT", "F-006", "NOTE", "六次更正后的最终备注"),
    ]
    specs.append(CommandSpec("F-EV6", kind="CORRECTION", category="CORRECTION",
                              events=events6, lines=[e.render() for e in events6],
                              role="correct6-wrapper"))
    # Update independent target expectation to final post-correction state.
    target6 = specs[2]
    target6.expected_speed = 45
    target6.speed = 120  # wire initial remains old; expected is final checklist
    target6.expected_sections[0].speed_kmh = 45
    target6.expected_sections[0].frm = "新沈阳北"
    target6.expected_sections[0].to = "新长春西"
    target6.expected_sections[0].start_m = 310000
    target6.expected_sections[0].end_m = 312500
    target6.expected_note = "六次更正后的最终备注"

    # 4. Correction then revocation then same ID re-registration.
    rv = SectionSpec("SR", "陇海线", "郑州东", "徐州东", 400000, 403000, 100)
    specs.append(CommandSpec("F-RV", category="SPEED_LIMIT", speed=100,
                             lines=[rv.render()], note="撤销链原件",
                             expected_sections=[rv], role="revoke-reregister-old"))
    cor = EventSpec(1, "CORRECT", "F-RV", "SPEED_KMH", "70")
    specs.append(CommandSpec("F-RV-COR", kind="CORRECTION", category="CORRECTION",
                             events=[cor], lines=[cor.render()], role="revoke-chain-correct"))
    specs[-2].expected_speed = 70
    specs[-2].expected_sections[0].speed_kmh = 70
    can = EventSpec(1, "REVOKE", "F-RV")
    specs.append(CommandSpec("F-RV-CAN", kind="CANCELLATION", category="CANCELLATION",
                             events=[can], lines=[can.render()], role="revoke-chain-cancel"))
    specs[-3].expected_effective = False
    specs[-3].expected_disposition = "REVOKED"
    specs[-3].expected_manual = False
    rv2 = SectionSpec("SR2", "陇海线", "郑州东", "商丘", 410000, 414000, 90)
    specs.append(CommandSpec("F-RV", category="SPEED_LIMIT", speed=90,
                             lines=[rv2.render()], note="撤销后同编号重新登记",
                             expected_sections=[rv2], expected_speed=90,
                             role="revoke-reregister-new"))

    # 5. Duplicate complete registration: later arrival wins.
    d1 = SectionSpec("D1", "沪昆线", "上海虹桥", "杭州东", 500000, 502000, 140)
    d2 = SectionSpec("D2", "沪昆线", "上海虹桥", "嘉兴南", 501000, 503500, 110)
    specs.append(CommandSpec("F-DUP", category="SPEED_LIMIT", speed=140,
                             lines=[d1.render()], expected_sections=[d1],
                             expected_disposition="SUPERSEDED_BY_DUPLICATE",
                             expected_effective=False, role="duplicate-old"))
    specs.append(CommandSpec("F-DUP", category="SPEED_LIMIT", speed=110,
                             lines=[d2.render()], expected_sections=[d2],
                             expected_speed=110, role="duplicate-new"))

    # 6. Correction-only and header-only explicit outcomes.
    unknown_cor = EventSpec(1, "CORRECT", "F-MISSING", "SPEED_KMH", "55")
    specs.append(CommandSpec("F-COR-ONLY", kind="CORRECTION", category="CORRECTION",
                             events=[unknown_cor], lines=[unknown_cor.render()],
                             expected_disposition="CORRECTION_TARGET_MISSING",
                             expected_manual=True, role="correction-only-missing"))
    specs.append(CommandSpec("F-HEADER", category="HEADER_ONLY",
                             speed=None, note="仅头部无区段",
                             expected_category="HEADER_ONLY", expected_speed=None,
                             expected_sections=[], expected_blocks=[],
                             expected_disposition="HEADER_ONLY_EFFECTIVE",
                             role="header-only"))

    # 7. Unknown revocation wrapper.
    unknown_can = EventSpec(1, "REVOKE", "F-NO-SUCH")
    specs.append(CommandSpec("F-CAN-ONLY", kind="CANCELLATION", category="CANCELLATION",
                             events=[unknown_can], lines=[unknown_can.render()],
                             expected_disposition="REVOCATION_TARGET_MISSING",
                             expected_manual=True, role="cancellation-only-missing"))

    # 8. Illegal escape in a section value; exact backslash offset filled later.
    bad_escape_line = "SECTION|ID=BE1|LINE=兰新线|FROM=兰州\\q西|TO=乌鲁木齐|START=K600+000|END=K605+000|SPEED=80\n"
    specs.append(CommandSpec("F-BAD-ESC", category="SPEED_LIMIT", speed=80,
                             lines=[bad_escape_line], expected_status="ILLEGAL_ESCAPE",
                             expected_findings=[
                                 finding("ILLEGAL_ESCAPE", -1, -1,
                                         "illegal backslash escape \\q"),
                                 finding("INVALID_SECTION_LIST", -1, -1,
                                         "section requires line and station names"),
                             ],
                             role="bad-escape"))

    # 9. Structurally invalid section list (bad mileage), line start is location.
    bad_section_line = "SECTION|ID=BS1|LINE=成昆线|FROM=成都东|TO=昆明南|START=not-mileage|END=K700+000|SPEED=70\n"
    specs.append(CommandSpec("F-BAD-SEC", category="SPEED_LIMIT", speed=70,
                             lines=[bad_section_line], expected_status="INVALID_SECTION_LIST",
                             expected_findings=[finding("INVALID_SECTION_LIST", -1, -1,
                                                        "invalid section start mileage")],
                             role="bad-section"))

    # 10. Complete good command immediately before corrupted and unclosed tail.
    before_bad = SectionSpec("PB", "胶济线", "济南", "青岛", 800000, 804000, 100)
    specs.append(CommandSpec("F-BEFORE-DAMAGE", category="SPEED_LIMIT", speed=100,
                             lines=[before_bad.render()], expected_sections=[before_bad],
                             role="before-damage"))
    second_bad = "SECTION|ID=BS2|LINE=宁杭线|FROM=南京南|TO=杭州东|START=K900+000|END=K899+000|SPEED=60\n"
    specs.append(CommandSpec("F-BAD-ORDER", category="SPEED_LIMIT", speed=60,
                             lines=[second_bad], expected_status="INVALID_SECTION_LIST",
                             expected_findings=[finding("INVALID_SECTION_LIST", -1, -1,
                                                        "section end mileage precedes start mileage")],
                             role="bad-order"))
    before_unclosed = SectionSpec("PU", "京九线", "南昌西", "赣州西", 900000, 903000, 85)
    specs.append(CommandSpec("F-BEFORE-UNCLOSED", category="SPEED_LIMIT", speed=85,
                             lines=[before_unclosed.render()], expected_sections=[before_unclosed],
                             role="before-unclosed"))
    unclosed_header = "@RR1|ID=F-UNCLOSED|KIND=REVEAL|CATEGORY=SPEED_LIMIT|SPEED=95\n"
    u1 = SectionSpec("U1", "京九线", "赣州西", "深圳北", 950000, 954000, 95)
    unclosed_section = u1.render()
    unclosed_note = "NOTE|TEXT=末尾未闭合命令的最后备注\n"
    specs.append(CommandSpec("F-UNCLOSED", category="SPEED_LIMIT", speed=95,
                             lines=[unclosed_section, unclosed_note], has_end=False,
                             expected_status="UNCLOSED_COMMAND",
                             expected_sections=[u1],
                             expected_note="末尾未闭合命令的最后备注",
                             expected_findings=[finding("UNCLOSED_COMMAND", -1, -1,
                                                        "command has no @END marker")],
                             role="unclosed-tail"))
    # Replace rendered spec's render for the unclosed command by using custom lines;
    # CommandSpec.render already does header + lines + no end, so this is fine.
    return specs, {"target_bytes": 0, "profile": "functional", "seed": 20261212}


def build_scale_profile(profile: str, target_bytes: int, command_count: int, seed: int) -> Tuple[List[CommandSpec], Dict[str, Any]]:
    rng = random.Random(seed)
    special, meta = build_functional()
    # The functional fixture is also the deterministic edge-case battery.
    special_count = len(special)
    if special_count >= command_count:
        raise ValueError(f"special fixture {special_count} exceeds {command_count}")
    bulk_count = command_count - special_count
    tail_spec = special[-1]
    if tail_spec.role != "unclosed-tail":
        raise RuntimeError("the final functional probe must be the tail-unclosed command")
    edge_specs = special[:-1]

    builder = StreamBuilder()
    for spec in special:
        builder.add_command(spec)
    special_bytes = builder.size

    bulk_specs: List[CommandSpec] = []
    fixed_sizes: List[int] = []
    for i in range(1, bulk_count + 1):
        probe = make_bulk_command(i, rng, note_bytes=128, total_commands=command_count)
        rendered = probe.render()
        fixed_sizes.append(utf8_len(rendered) - utf8_len(probe.note or ""))
        bulk_specs.append(probe)

    note_pool = target_bytes - special_bytes - sum(fixed_sizes)
    if note_pool < bulk_count * 64:
        raise RuntimeError(f"scale target too small for note allocation: {note_pool}")
    base_note_bytes = note_pool // bulk_count
    remainder = note_pool % bulk_count
    for index, spec in enumerate(bulk_specs):
        note_bytes = base_note_bytes + (1 if index < remainder else 0)
        spec.note = set_bulk_note_text(spec.command_id, index + 1, note_bytes)
        spec.note_escape = False
        spec.expected_note = canonical(spec.note)

    # Keep the actual UNCLOSED probe at the end of the scale stream so the
    # corpus exercises EOF truncation rather than only next-command preemption.
    specs = list(edge_specs) + bulk_specs + [tail_spec]

    return specs, {
        "target_bytes": target_bytes,
        "command_count": command_count,
        "special_command_count": special_count,
        "bulk_command_count": bulk_count,
        "seed": seed,
        "note_bytes_total": note_pool,
        "note_bytes_average": note_pool // bulk_count,
        "tail_unclosed_last": True,
        "thresholds": thresholds_for(profile),
    }


def thresholds_for(profile: str) -> Dict[str, Any]:
    if profile == "min":
        return {
            "selected_combo": "item7_low_memory",
            "all_modes_min_throughput_mib_s": 26.0,
            "max_peak_rss_kib": 160 * MIB // 1024,
            "max_latency_p99_ns": 40_000_000,
            "item6_burst_throughput_mib_s": 55.0,
            "item6_burst_rss_kib": 384 * MIB // 1024,
            "item6_burst_p99_ns": 18_000_000,
        }
    if profile == "max":
        return {
            "selected_combo": "item7_low_memory",
            "all_modes_min_throughput_mib_s": 26.0,
            "max_peak_rss_kib": 160 * MIB // 1024,
            "max_latency_p99_ns": 40_000_000,
            "item6_burst_throughput_mib_s": 55.0,
            "item6_burst_rss_kib": 384 * MIB // 1024,
            "item6_burst_p99_ns": 18_000_000,
            "item7_low_memory_throughput_mib_s": 26.0,
            "item7_low_memory_rss_kib": 160 * MIB // 1024,
            "item7_low_memory_p99_ns": 40_000_000,
            "item7_high_throughput_throughput_mib_s": 100.0,
            "item7_high_throughput_p99_ns": 9_000_000,
            "item7_high_throughput_rss_kib": 512 * MIB // 1024,
        }
    return {}


def write_jsonl(path: Path, rows: List[Dict[str, Any]]) -> None:
    with path.open("w", encoding="utf-8", newline="\n") as out:
        for row in rows:
            out.write(json.dumps(row, ensure_ascii=False, separators=(",", ":")))
            out.write("\n")


def prepare_expected_offsets(specs: List[CommandSpec], data: bytes, spans: List[Dict[str, Any]]) -> None:
    """Fill exact source offsets for synthetic error findings and sections."""
    backslash_q = chr(92) + "q"
    for spec, span in zip(specs, spans):
        start = span["start_offset"]
        # Section offsets are line starts in the rendered stream.  The generator
        # knows line prefixes; locate each rendered line from command span.
        command_bytes = data[start:span["end_offset"]].decode("utf-8")
        line_offset = start
        event_index = 0
        for line in command_bytes.splitlines(keepends=True):
            line_bytes = line.encode("utf-8")
            stripped = line.rstrip("\r\n")
            if stripped.startswith("SECTION|"):
                for sec in spec.expected_sections or []:
                    if f"ID={sec.section_id}|" in stripped:
                        sec.offset = line_offset
            elif stripped.startswith("BLOCK|"):
                for block in spec.expected_blocks or []:
                    if f"ID={block.block_id}|" in stripped:
                        block.offset = line_offset
            elif stripped.startswith("EVENT|") and event_index < len(spec.events):
                spec.events[event_index].offset = line_offset
                event_index += 1
            # Error positions authored as -1 are resolved from the raw line.
            for finding_obj in spec.expected_findings:
                if finding_obj["offset"] != -1:
                    continue
                cat = finding_obj["category"]
                if cat == "UNCLOSED_COMMAND":
                    finding_obj["offset"] = start
                    finding_obj["line_start"] = start
                elif cat == "ILLEGAL_ESCAPE":
                    # Find the known bad field's backslash after '='.
                    if "FROM=" in stripped and backslash_q in stripped:
                        value_marker = stripped.find("FROM=") + len("FROM=")
                        slash = stripped.find(backslash_q, value_marker)
                        if slash >= 0:
                            byte_slash = len(stripped[:slash].encode("utf-8"))
                            finding_obj["offset"] = line_offset + byte_slash
                            finding_obj["line_start"] = line_offset
                elif cat == "INVALID_SECTION_LIST":
                    if stripped.startswith("SECTION|") and finding_obj["offset"] == -1:
                        finding_obj["offset"] = line_offset
                        finding_obj["line_start"] = line_offset
            line_offset += len(line_bytes)


def generate_profile(root: Path, profile: str, seed: int) -> Path:
    out_dir = root / profile
    out_dir.mkdir(parents=True, exist_ok=True)
    if profile == "functional":
        specs, meta = build_functional()
        target_bytes = 0
        command_count = len(specs)
    elif profile == "min":
        target_bytes = 9 * MIB
        command_count = 600
        specs, meta = build_scale_profile(profile, target_bytes, command_count, seed)
    elif profile == "max":
        target_bytes = 32 * MIB
        command_count = 2000
        specs, meta = build_scale_profile(profile, target_bytes, command_count, seed)
    else:
        raise ValueError(profile)

    builder = StreamBuilder()
    spans = [builder.add_command(spec) for spec in specs]
    data = builder.bytes()
    prepare_expected_offsets(specs, data, spans)

    ledger = IndependentLedger()
    expected_ledger: List[Dict[str, Any]] = []
    for spec, span in zip(specs, spans):
        expected_ledger.append(ledger.add(spec, span))

    expected_dispatch = [row for row in expected_ledger
                         if row["kind"] == "REVEAL" and row["status"] == "OK" and row["effective"]]
    expected_findings: List[Dict[str, Any]] = []
    for row in expected_ledger:
        for finding_obj in row["findings"]:
            if finding_obj["category"] not in ("OK", "UNEXPECTED_LINE", "COMMAND_ID_MISMATCH"):
                expected_findings.append({
                    "seq": row["seq"],
                    "command_id": row["command_id"],
                    "category": finding_obj["category"],
                    "message": finding_obj.get("message", ""),
                    "offset": finding_obj["offset"],
                    "line_start": finding_obj["line_start"],
                })

    (out_dir / "stream.reveal").write_bytes(data)
    write_jsonl(out_dir / "ledger.expected.jsonl", expected_ledger)
    write_jsonl(out_dir / "dispatch.expected.jsonl", expected_dispatch)
    write_jsonl(out_dir / "findings.expected.jsonl", expected_findings)

    # Remove generator-only helper before writing manifest? Rows retain _spec_role;
    # acceptance ignores underscore keys, but provide a clean checklist too.
    checklist = {
        "profile": profile,
        "seed": seed,
        "bytes": len(data),
        "target_bytes": target_bytes,
        "command_count": len(specs),
        "ledger_count": len(expected_ledger),
        "dispatch_count": len(expected_dispatch),
        "finding_count": len(expected_findings),
        "thresholds": thresholds_for(profile),
        "scenario_counts": {
            "correction_wrappers": sum(s.kind == "CORRECTION" for s in specs),
            "cancellation_wrappers": sum(s.kind == "CANCELLATION" for s in specs),
            "duplicate_id_commands": sum(1 for s in specs if s.role == "duplicate-old" or s.role == "duplicate-new"),
            "damaged_commands": sum(s.expected_status != "OK" for s in specs),
            "header_only": sum(s.role == "header-only" for s in specs),
            "max_six_event_commands": sum(len(s.events) == 6 for s in specs),
            "tail_unclosed_last": bool(specs and specs[-1].role == "unclosed-tail"),
        },
        "protocol": "RailReveal/1",
        "canonical_rules": {
            "speed": "integer km/h",
            "mileage": "integer meters",
            "station_text": "Unicode NFC-ish trim/full-width/whitespace normalization",
            "replacement_char_allowed": False,
        },
        "meta": meta,
    }
    (out_dir / "manifest.json").write_text(json.dumps(checklist, ensure_ascii=False, indent=2) + "\n",
                                           encoding="utf-8")
    rules = {
        "speed_unit": "km/h_integer",
        "mileage_unit": "meters_integer",
        "mileage_inputs": ["K102+300", "102300", "K102300"],
        "station_normalization": ["trim", "full_width_ascii_compatibility", "collapse_whitespace"],
        "escape_sequences": ["\\\\", "\\\"", "\\|", "\\n", "\\r", "\\t", "\\uXXXX", "\\Uxxxxxxxx"],
        "statuses": ["OK", "UNCLOSED_COMMAND", "ILLEGAL_ESCAPE", "INVALID_SECTION_LIST"],
        "arrival_modes": ["byte", "bytes:16", "chunk:4096", "burst:256k"],
    }
    (out_dir / "rules.json").write_text(json.dumps(rules, ensure_ascii=False, indent=2) + "\n",
                                        encoding="utf-8")
    print(f"{profile}: {len(data)} bytes ({len(data)/MIB:.3f} MiB), "
          f"commands={len(specs)}, dispatch={len(expected_dispatch)}, findings={len(expected_findings)}")
    return out_dir


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", default="work/corpus", help="output root")
    parser.add_argument("--profiles", default="functional,min,max",
                        help="comma-separated profiles")
    parser.add_argument("--seed", type=int, default=20261212)
    args = parser.parse_args(argv)
    root = Path(args.out)
    root.mkdir(parents=True, exist_ok=True)
    for profile in args.profiles.split(","):
        profile = profile.strip()
        if profile:
            generate_profile(root, profile, args.seed + (1 if profile == "min" else 2 if profile == "max" else 0))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
