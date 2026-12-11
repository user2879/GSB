#!/usr/bin/env python3
"""Generate deterministic rotation corpora and independent truth metadata.

The generator never imports or executes the C++ parser. It records the values
it wrote (and hashes for very large values), so it is an independent oracle for
the acceptance harness.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import random
from pathlib import Path
from typing import Any, Iterable


MIB = 1024 * 1024


def esc_key(text: str) -> str:
    out: list[str] = []
    for i, ch in enumerate(text):
        if ch == "\\":
            out.append("\\\\")
        elif ch == " ":
            out.append("\\ ")
        elif ch == "\t":
            out.append("\\t")
        elif ch == "\n":
            out.append("\\n")
        elif ch in "{}|=;":
            out.append("\\" + ch)
        elif ch == "#":
            out.append("\\#")
        elif ord(ch) > 0x7F and i % 2 == 0:
            out.append(unicode_escape(ch))
        else:
            out.append(ch)
    return "".join(out)


def unicode_escape(ch: str) -> str:
    cp = ord(ch)
    if cp <= 0xFFFF:
        return f"\\u{cp:04X}"
    cp -= 0x10000
    hi = 0xD800 + (cp >> 10)
    lo = 0xDC00 + (cp & 0x3FF)
    return f"\\u{hi:04X}\\u{lo:04X}"


def esc_value(text: str, mix_unicode: bool = True) -> str:
    out: list[str] = []
    for i, ch in enumerate(text):
        if ch == "\\":
            out.append("\\\\")
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif ch == '"':
            out.append('\\"')
        elif ch == "|":
            out.append("\\|")
        elif ord(ch) > 0x7F and mix_unicode and i % 3 == 0:
            out.append(unicode_escape(ch))
        else:
            out.append(ch)
    return "".join(out)


def set_nested(root: dict[str, Any], path: Iterable[str], key: str, value: Any) -> None:
    node = root
    for part in path:
        node = node.setdefault(part, {})
        if not isinstance(node, dict):
            raise RuntimeError("parameter path collides with a scalar")
    node[key] = value


class Delivery:
    def __init__(self, delivery_id: str, full_truth: bool) -> None:
        self.delivery_id = delivery_id
        self.full_truth = full_truth
        self.lines = bytearray()
        self.params: dict[str, Any] = {}
        self.statuses: list[dict[str, str]] = []
        self.entry_count = 0
        self.block_lines: set[int] = set()

    def add_start(self, start_line: str | None = None) -> None:
        raw_id = start_line if start_line is not None else esc_key(self.delivery_id)
        # Body lines may have been emitted first; the start event always owns
        # the first byte of the record.
        self.lines[0:0] = f"@BEGIN|{raw_id}\n".encode("utf-8")

    def scalar(
        self,
        path: tuple[str, ...],
        key: str,
        value: str,
        indent: int = 0,
    ) -> None:
        k = esc_key(key)
        v = esc_value(value)
        line = ("  " * indent + f"{k} = {v}\n").encode("utf-8")
        self.lines += line
        set_nested(self.params, path, key, value)
        self.entry_count += 1

    def begin_block(self, path: tuple[str, ...], name: str, indent: int = 0) -> None:
        k = esc_key(name)
        self.lines += ("  " * indent + f"{k} {{\n").encode("utf-8")
        set_nested(self.params, path, name, {})

    def end_block(self, indent: int = 0) -> None:
        self.lines += ("  " * indent + "}\n").encode("utf-8")

    def empty_block(self, path: tuple[str, ...], name: str, indent: int = 0) -> None:
        k = esc_key(name)
        self.lines += ("  " * indent + f"{k} {{}}\n").encode("utf-8")
        set_nested(self.params, path, name, {})

    def one_line_block(self, path: tuple[str, ...], name: str,
                       items: list[tuple[str, str]], indent: int = 0) -> None:
        k = esc_key(name)
        body = "; ".join(f"{esc_key(a)} = {esc_value(b)}" for a, b in items)
        self.lines += ("  " * indent + f"{k} {{ {body} }}\n").encode("utf-8")
        child: dict[str, Any] = {}
        for a, b in items:
            child[a] = b
            self.entry_count += 1
        set_nested(self.params, path, name, child)

    def status(self, source: str, state: str, message: str) -> None:
        self.lines += (
            f"@STATUS|{esc_key(source)}|{esc_value(state)}|{esc_value(message)}\n"
        ).encode("utf-8")
        self.statuses.append({"source": source, "state": state, "message": message})

    def finish(self, end_status: str) -> tuple[bytes, int]:
        self.lines += f"@END|{esc_value(end_status)}\n".encode("utf-8")
        return bytes(self.lines), len(self.lines) - len(
            f"@END|{esc_value(end_status)}\n".encode("utf-8")
        )


def canonical_json_hash(value: Any) -> str:
    encoded = json.dumps(
        value, ensure_ascii=False, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def truth_record(rec: Delivery, rec_bytes: bytes, start: int,
                 end_line_rel: int) -> dict[str, Any]:
    raw_hash = hashlib.sha256(rec_bytes).hexdigest()
    item: dict[str, Any] = {
        "delivery_id": rec.delivery_id,
        "start_logical": start,
        "end_logical": start + end_line_rel,
        "end_complete_logical": start + len(rec_bytes),
        "raw_sha256": raw_hash,
        "raw_length": len(rec_bytes),
        "statuses": rec.statuses,
        "entry_count": rec.entry_count,
    }
    # end_status is set by the caller in a small wrapper below.
    if rec.full_truth:
        item["params"] = rec.params
    else:
        item["params_sha256"] = canonical_json_hash(rec.params)
    return item


def append_delivery(stream: bytearray, rec: Delivery, end_status: str,
                    truth: list[dict[str, Any]]) -> None:
    rec.add_start()
    rec_bytes, end_rel = rec.finish(end_status)
    start = len(stream)
    stream += rec_bytes
    item = truth_record(rec, rec_bytes, start, end_rel)
    item["end_status"] = end_status
    truth.append(item)


def write_jsonl(path: Path, rows: Iterable[dict[str, Any]]) -> None:
    with path.open("w", encoding="utf-8", newline="\n") as out:
        for row in rows:
            out.write(json.dumps(row, ensure_ascii=False, sort_keys=True,
                                 separators=(",", ":")))
            out.write("\n")


def split_stream(stream_path: Path, out_dir: Path, *, max_file_bytes: int | None = None,
                 cuts: list[int] | None = None) -> dict[str, Any]:
    total = stream_path.stat().st_size
    if cuts is None:
        if max_file_bytes is None or max_file_bytes <= 0:
            cuts = [total]
        else:
            cuts = []
            p = max_file_bytes
            while p < total:
                cuts.append(p)
                p += max_file_bytes
            cuts.append(total)
    cuts = sorted({c for c in cuts if 0 < c <= total})
    if not cuts or cuts[-1] != total:
        cuts.append(total)
    rot = out_dir / "rotations"
    rot.mkdir(parents=True, exist_ok=True)
    files: list[dict[str, Any]] = []
    with stream_path.open("rb") as src:
        start = 0
        for i, cut in enumerate(cuts):
            name = f"rotation-{i:05d}.log"
            dst = rot / name
            remaining = cut - start
            with dst.open("wb") as out:
                while remaining:
                    chunk = src.read(min(remaining, MIB))
                    if not chunk:
                        raise RuntimeError("unexpected end of canonical stream")
                    out.write(chunk)
                    remaining -= len(chunk)
            files.append({"name": name, "size": cut - start, "start": start})
            start = cut
    if start != total:
        raise RuntimeError("split did not consume the canonical stream")
    manifest = {"total_bytes": total, "files": files, "cuts": cuts}
    (out_dir / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    return manifest


def make_functional(out: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    stream = bytearray()
    truth: list[dict[str, Any]] = []

    r1 = Delivery("D-0001", True)
    r1.status("injector", "READY", "进样器就绪")
    r1.status("detector", "EQUILIBRATING", "检测器平衡中")
    append_delivery(stream, r1, "BALANCING", truth)

    r2 = Delivery("D 0002", True)
    r2.scalar((), "sample name", "血浆 样品")
    r2.scalar((), "solvent", "甲\\醇 / 水")
    r2.begin_block((), "acquisition")
    r2.one_line_block(("acquisition",), "scan", [("mode", "centroid"), ("cycles", "3")])
    r2.empty_block(("acquisition",), "empty")
    r2.begin_block(("acquisition",), "one")
    r2.scalar(("acquisition", "one"), "only", "一")
    r2.end_block()
    r2.begin_block(("acquisition",), "nested")
    r2.scalar(("acquisition", "nested"), "emoji", "🔭")
    r2.scalar(("acquisition", "nested"), "path", "C:\\data\\样品")
    r2.scalar(("acquisition", "nested"), "备注", "换行\n制表\t结束")
    r2.end_block()
    r2.end_block()
    r2.status("injector", "INJECTING", "进样器就绪|等待")
    r2.status("detector", "ACQUIRING", "检测器采集中")
    append_delivery(stream, r2, "COLLECTING", truth)

    r3 = Delivery("D-0003", True)
    r3.begin_block((), "acquisition")
    r3.begin_block(("acquisition",), "method")
    r3.scalar(("acquisition", "method"), "ion mode", "positive")
    r3.scalar(("acquisition", "method"), "source", "ESI\\APCI")
    r3.end_block()
    r3.begin_block(("acquisition",), "gradient")
    r3.scalar(("acquisition", "gradient"), "solvent", "甲醇/水")
    r3.scalar(("acquisition", "gradient"), "program", "0.0=5;1.0=95;2.0=95")
    r3.end_block()
    r3.end_block()
    r3.status("detector", "ACQUIRING", "采集参数已切换")
    append_delivery(stream, r3, "COMPLETED", truth)

    stream_path = out / "stream.sdr"
    stream_path.write_bytes(stream)
    write_jsonl(out / "truth.jsonl", truth)
    # Deliberately split through UTF-8, escapes, surrogate pairs and an end line.
    raw = bytes(stream)
    probes = [b"\\u", b"\\uD83D\\uDD2D", "样品".encode(), b"@END|COLLECTING"]
    cuts: set[int] = set()
    for probe in probes:
        p = raw.find(probe)
        if p >= 0:
            for delta in (1, 2, 3):
                if 0 < p + delta < len(raw):
                    cuts.add(p + delta)
    cuts.update({7, 41, 97, 211, len(raw) // 2, len(raw) - 3})
    split_stream(stream_path, out, cuts=sorted(cuts))


def raw_record(stream: bytearray, case: str, delivery_id: str,
               body: str, end: str | None) -> tuple[int, bytes]:
    start = len(stream)
    rid = esc_key(delivery_id)
    rec = f"@BEGIN|{rid}\n{body}"
    if end is not None:
        rec += f"@END|{esc_value(end)}\n"
    rec_bytes = rec.encode("utf-8")
    stream += rec_bytes
    return start, rec_bytes


def make_faults(out: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    stream = bytearray()
    truth: list[dict[str, Any]] = []
    errors: list[dict[str, Any]] = []
    pending: list[dict[str, Any]] = []

    start, rec = raw_record(stream, "ok1", "F-OK-1", "k = v\n", "DONE")
    rec_id = Delivery("F-OK-1", True)
    rec_id.params = {"k": "v"}
    rec_id.entry_count = 1
    item = truth_record(rec_id, rec, start, rec.find(b"@END|DONE\n"))
    item["end_status"] = "DONE"
    truth.append(item)

    start, rec = raw_record(stream, "bad-escape", "F-BAD-ESC", "bad = x\\q\n", "FAILED")
    rel = rec.find(b"\\q")
    errors.append({"category": "BAD_ESCAPE", "logical_offset": start + rel,
                   "delivery_id": "F-BAD-ESC", "record_start_logical": start})

    start, rec = raw_record(stream, "ok2", "F-OK-2", "中文 = 可用\n", "DONE")
    rec_id = Delivery("F-OK-2", True)
    rec_id.params = {"中文": "可用"}
    rec_id.entry_count = 1
    item = truth_record(rec_id, rec, start, rec.find(b"@END|DONE\n"))
    item["end_status"] = "DONE"
    truth.append(item)

    start, rec = raw_record(stream, "lone", "F-LONE", "x = \\uD800\n", "DONE")
    rel = rec.find(b"\\uD800")
    errors.append({"category": "LONE_SURROGATE", "logical_offset": start + rel,
                   "delivery_id": "F-LONE", "record_start_logical": start})

    start, rec = raw_record(stream, "bad-end", "F-BAD-END", "x = y\n", None)
    # Keep the malformed end marker but make it an explicit bad-end record.
    end_line = b"@END\n"
    stream += end_line
    rec += end_line
    errors.append({"category": "BAD_END", "logical_offset": start + len(rec) - len(end_line),
                   "delivery_id": "F-BAD-END", "record_start_logical": start})

    start, rec = raw_record(stream, "ok3", "F-OK-3", "x = 3\n", "DONE")
    rec_id = Delivery("F-OK-3", True)
    rec_id.params = {"x": "3"}
    rec_id.entry_count = 1
    item = truth_record(rec_id, rec, start, rec.find(b"@END|DONE\n"))
    item["end_status"] = "DONE"
    truth.append(item)

    start, _ = raw_record(stream, "cut", "F-CUT", "acq {\n 中文 = 未闭合\n", None)
    errors.append({"category": "UNCLOSED_DELIVERY", "logical_offset": start,
                   "delivery_id": "F-CUT", "record_start_logical": start})
    pending.append({"delivery_id": "F-CUT", "start_logical": start,
                    "current_logical": len(stream)})

    stream_path = out / "stream.sdr"
    stream_path.write_bytes(stream)
    write_jsonl(out / "truth.jsonl", truth)
    write_jsonl(out / "errors_expected.jsonl", errors)
    write_jsonl(out / "pending_expected.jsonl", pending)
    split_stream(stream_path, out, cuts=[1, 17, 39, 80, len(stream) // 2,
                                         len(stream) - 1, len(stream)])


def make_pending(out: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    stream = bytearray()
    truth: list[dict[str, Any]] = []

    r1 = Delivery("P-OK", True)
    r1.scalar((), "k", "v")
    append_delivery(stream, r1, "DONE", truth)

    r2 = Delivery("P-SPAN", True)
    r2.add_start()
    r2.begin_block((), "acquisition")
    for i in range(18):
        r2.scalar(("acquisition",), f"step {i}", f"值-{i}")
    # Deliberately no end event.
    rec_bytes, _ = r2.finish("UNUSED")
    rec_bytes = rec_bytes[: rec_bytes.rfind(b"@END|")]
    start = len(stream)
    stream += rec_bytes
    pending = [{"delivery_id": "P-SPAN", "start_logical": start,
                "current_logical": len(stream)}]

    stream_path = out / "stream.sdr"
    stream_path.write_bytes(stream)
    write_jsonl(out / "truth.jsonl", truth)
    write_jsonl(out / "pending_expected.jsonl", pending)
    write_jsonl(out / "errors_expected.jsonl", [{
        "category": "UNCLOSED_DELIVERY",
        "logical_offset": pending[0]["start_logical"],
        "delivery_id": pending[0]["delivery_id"],
        "record_start_logical": pending[0]["start_logical"],
    }])
    split_stream(stream_path, out, max_file_bytes=64)


def payload_bytes(size: int, seed: int) -> tuple[str, bool]:
    rnd = random.Random(seed)
    alphabet = b"ACGT0123456789abcdefghijklmnopqrstuvwxyz"
    unit = bytes(alphabet[rnd.randrange(len(alphabet))] for _ in range(65536))
    buf = bytearray((unit * ((size + len(unit) - 1) // len(unit)))[:size])
    for pos in range(0, max(0, size - 24), 65536):
        marker = "样品溶剂缓冲样品".encode("utf-8")
        buf[pos:pos + len(marker)] = marker
    # The byte edits above preserve valid UTF-8 because marker boundaries are
    # chosen on ASCII positions and the marker itself is complete.
    return bytes(buf).decode("utf-8", errors="strict"), True


def make_perf(out: Path, total_mib: int, max_file_mib: int,
              big_block_mib: int, seed: int) -> None:
    out.mkdir(parents=True, exist_ok=True)
    target = total_mib * MIB
    stream = bytearray()
    truth: list[dict[str, Any]] = []
    idx = 0
    big_done = False
    while len(stream) < target:
        rec = Delivery(f"PERF-{idx:06d}", False)
        if not big_done:
            size = big_block_mib * MIB + 12345
            big_done = True
        else:
            size = min(3 * MIB + (idx % 7) * 65536,
                       max(256 * 1024, target - len(stream) - 4096))
        text, _ = payload_bytes(size, seed + idx)
        rec.scalar((), "sample name", f"样品批-{idx}")
        rec.scalar((), "solvent", "甲醇/水")
        rec.begin_block((), "acquisition")
        rec.begin_block(("acquisition",), "large nested block")
        rec.scalar(("acquisition", "large nested block"), f"payload {idx}", text)
        rec.end_block()
        rec.begin_block(("acquisition",), "scan")
        rec.scalar(("acquisition", "scan"), "mode", "centroid")
        rec.end_block()
        rec.end_block()
        rec.status("injector", "READY", f"进样器准备-{idx}")
        rec.status("detector", "ACQUIRING", f"检测器采集-{idx}")
        status = "COLLECTING" if idx % 3 else "COMPLETED"
        append_delivery(stream, rec, status, truth)
        idx += 1

    stream_path = out / "stream.sdr"
    stream_path.write_bytes(stream)
    write_jsonl(out / "truth.jsonl", truth)
    split_stream(stream_path, out, max_file_bytes=max_file_mib * MIB)
    (out / "meta.json").write_text(json.dumps({
        "total_bytes": len(stream), "records": len(truth),
        "max_file_bytes": max_file_mib * MIB,
        "big_block_bytes": big_block_mib * MIB + 12345,
        "seed": seed,
    }, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def make_all(root: Path, total_mib: int) -> None:
    make_functional(root / "functional")
    make_faults(root / "faults")
    make_pending(root / "pending")
    make_perf(root / "perf", total_mib, 24, 5, 20261212)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("functional")
    p.add_argument("--out", required=True, type=Path)

    p = sub.add_parser("faults")
    p.add_argument("--out", required=True, type=Path)

    p = sub.add_parser("pending")
    p.add_argument("--out", required=True, type=Path)

    p = sub.add_parser("perf")
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--total-mib", type=int, default=160)
    p.add_argument("--max-file-mib", type=int, default=24)
    p.add_argument("--big-block-mib", type=int, default=5)
    p.add_argument("--seed", type=int, default=20261212)

    p = sub.add_parser("split")
    p.add_argument("stream", type=Path)
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--max-file-mib", type=int, default=0)
    p.add_argument("--cuts", default="")

    p = sub.add_parser("all")
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--total-mib", type=int, default=160)

    args = parser.parse_args()
    if args.command == "functional":
        make_functional(args.out)
    elif args.command == "faults":
        make_faults(args.out)
    elif args.command == "pending":
        make_pending(args.out)
    elif args.command == "perf":
        make_perf(args.out, args.total_mib, args.max_file_mib,
                  args.big_block_mib, args.seed)
    elif args.command == "split":
        cuts = [int(x) for x in args.cuts.split(",") if x.strip()]
        split_stream(args.stream, args.out,
                     max_file_bytes=(args.max_file_mib * MIB if args.max_file_mib else None),
                     cuts=cuts or None)
    elif args.command == "all":
        make_all(args.out, args.total_mib)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
