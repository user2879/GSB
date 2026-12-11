#!/usr/bin/env python3
"""Generate reproducible acoustic segment streams for acceptance testing.

The generator intentionally creates the distribution described in the task:
long idle clusters, dense changeover/switching clusters, rare impact events in
all eight arrival bins, device-specific 30-minute follow-up bursts, and dirty
boundary rows.  It also writes the independent duration-share archive and a
manifest used by tools/acceptance.py.
"""

from __future__ import annotations

import argparse
import json
import random
from collections import defaultdict
from pathlib import Path
from typing import Any

STATES = ["空载", "换型", "密集切换", "正常运转", "异常冲击"]
BACKGROUND_DEVICES = [f"DEV-BG-{i:02d}" for i in range(12)]
IMPACT_DEVICES = [f"DEV-IMP-{i:02d}" for i in range(8)]
BASE_TIME = 1767225600.0  # 2026-01-01T00:00:00Z
WINDOW_SECONDS = 1800.0

PROFILES: list[dict[str, tuple[float, tuple[float, float]]]] = [
    {"空载": (0.72, (260.0, 900.0)), "正常运转": (0.20, (20.0, 180.0)),
     "换型": (0.06, (5.0, 60.0)), "密集切换": (0.02, (0.20, 3.0))},
    {"空载": (0.82, (300.0, 900.0)), "正常运转": (0.12, (20.0, 160.0)),
     "换型": (0.04, (4.0, 50.0)), "密集切换": (0.02, (0.20, 2.5))},
    {"空载": (0.22, (120.0, 600.0)), "换型": (0.43, (2.0, 45.0)),
     "密集切换": (0.28, (0.20, 4.0)), "正常运转": (0.07, (15.0, 120.0))},
    {"密集切换": (0.62, (0.15, 3.0)), "换型": (0.27, (1.0, 22.0)),
     "正常运转": (0.09, (10.0, 100.0)), "空载": (0.02, (80.0, 500.0))},
    {"正常运转": (0.55, (20.0, 180.0)), "空载": (0.14, (120.0, 700.0)),
     "换型": (0.20, (2.0, 40.0)), "密集切换": (0.11, (0.20, 3.0))},
    {"正常运转": (0.58, (20.0, 170.0)), "换型": (0.25, (2.0, 35.0)),
     "密集切换": (0.14, (0.20, 3.5)), "空载": (0.03, (100.0, 600.0))},
    {"空载": (0.55, (180.0, 900.0)), "正常运转": (0.30, (20.0, 160.0)),
     "换型": (0.10, (3.0, 45.0)), "密集切换": (0.05, (0.20, 3.0))},
    {"空载": (0.76, (300.0, 900.0)), "正常运转": (0.15, (20.0, 150.0)),
     "换型": (0.06, (4.0, 50.0)), "密集切换": (0.03, (0.20, 2.5))},
]


def weighted_state(rng: random.Random, profile: dict[str, tuple[float, tuple[float, float]]]) -> str:
    value = rng.random()
    cumulative = 0.0
    for state, (weight, _) in profile.items():
        cumulative += weight
        if value <= cumulative:
            return state
    return next(iter(profile))


def duration_for(rng: random.Random, state: str) -> float:
    if state == "空载":
        return rng.uniform(180.0, 900.0)
    if state == "正常运转":
        return rng.uniform(12.0, 180.0)
    if state == "换型":
        return rng.uniform(1.0, 55.0)
    if state == "密集切换":
        return rng.uniform(0.15, 4.0)
    return rng.uniform(0.1, 3.0)


def generate_base(length: int, seed: int) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    rng = random.Random(seed)
    records: list[dict[str, Any]] = []
    events: list[dict[str, Any]] = []
    sequence = 0

    def add(time: float, device: str, state: str, duration: float,
            kind: str = "background", event_id: int | None = None) -> dict[str, Any]:
        nonlocal sequence
        sequence += 1
        record = {
            "id": f"SEG-{sequence:07d}",
            "device": device,
            "state": state,
            "duration": round(duration, 3),
            "time": round(time, 3),
            "kind": kind,
            "event_id": event_id,
        }
        records.append(record)
        return record

    for bin_index in range(8):
        bin_size = length // 8 + (1 if bin_index < length % 8 else 0)
        bin_start = BASE_TIME + bin_index * 3 * 3600
        event_specs = [(bin_index, 0)]
        if length >= 100_000 and bin_index in (2, 5):
            event_specs.append((bin_index, 1))

        burst_rows = 0
        event_items: list[dict[str, Any]] = []
        for extra_index, (_, extra) in enumerate(event_specs):
            event_index = len(events)
            device = IMPACT_DEVICES[(bin_index + extra * 3) % len(IMPACT_DEVICES)]
            event_time = bin_start + rng.uniform(1200.0, 7600.0)
            burst_size = rng.randint(42, 78) if extra == 0 else rng.randint(28, 52)
            impact_duration = rng.uniform(0.10, 2.8)
            event_record = add(event_time, device, "异常冲击", impact_duration,
                               kind="impact", event_id=event_index)
            event_items.append(event_record)
            events.append({
                "event_index": event_index,
                "device": device,
                "time": round(event_time, 3),
                "end": round(event_time + WINDOW_SECONDS, 3),
                "bin": bin_index,
                "planned_burst_rows": burst_size + 1,
                "impact_segment_id": event_record["id"],
            })
            burst_rows += 1 + burst_size

            for burst_index in range(burst_size):
                follow_time = event_time + burst_index * rng.uniform(1.0, 17.0) + rng.random()
                choice = rng.random()
                if choice < 0.62:
                    state = "密集切换"
                elif choice < 0.84:
                    state = "换型"
                elif choice < 0.97:
                    state = "正常运转"
                else:
                    state = "空载"
                record = add(follow_time, device, state, duration_for(rng, state),
                             kind="window_burst", event_id=event_index)
                event_items.append(record)

        background_count = max(0, bin_size - burst_rows)
        background_times = sorted(
            bin_start + rng.random() * 3 * 3600 for _ in range(background_count)
        )
        background_items: list[dict[str, Any]] = []
        profile = PROFILES[bin_index]
        for time in background_times:
            state = weighted_state(rng, profile)
            device = rng.choice(BACKGROUND_DEVICES)
            record = add(time, device, state, duration_for(rng, state))
            background_items.append(record)

        # Records are collected in creation order; the global sort below makes
        # the final file follow entry time and then renumbers segment IDs.
        _ = event_items
        _ = background_items

    # Renumber all records in global chronological/file order.
    records.sort(key=lambda item: (item["time"], item["id"]))
    for index, record in enumerate(records, start=1):
        record["id"] = f"SEG-{index:07d}"
        if record.get("kind") == "impact" and record.get("event_id") is not None:
            events[record["event_id"]]["impact_segment_id"] = record["id"]

    assert len(records) == length, (len(records), length)
    return records, events


def write_archive(path: Path, records: list[dict[str, Any]]) -> dict[str, float]:
    duration_by_state: dict[str, float] = defaultdict(float)
    for record in records:
        duration_by_state[record["state"]] += record["duration"]
    total = sum(duration_by_state.values())
    shares = {state: duration_by_state.get(state, 0.0) / total for state in STATES}
    with path.open("w", encoding="utf-8") as out:
        for state in STATES:
            out.write(f"{state} {shares[state]:.10f}\n")
    return shares


def inject_edge_rows(base_lines: list[str], seed: int, edge_count: int) -> tuple[list[str], list[dict[str, Any]]]:
    rng = random.Random(seed + 777)
    edge_rows: list[dict[str, Any]] = []
    # Keep the main arrival stream globally ordered.  Boundary rows are appended
    # as a compact exception batch, including an explicitly old timestamp.
    final_lines = list(base_lines)
    type_cycle = ["duplicate", "unknown", "zero", "missing", "out_of_order", "malformed"]
    for edge_number in range(edge_count):
        kind = type_cycle[edge_number % len(type_cycle)]
        line = ""
        if kind == "duplicate":
            source = rng.choice(base_lines)
            line = source
        elif kind == "unknown":
            line = f"EDGE-UNKNOWN-{edge_number:04d} DEV-BG-02 未知状态 {rng.uniform(1, 20):.3f} {BASE_TIME + edge_number * 137:.3f}"
        elif kind == "zero":
            line = f"EDGE-ZERO-{edge_number:04d} DEV-BG-03 空载 0 {BASE_TIME + edge_number * 211:.3f}"
        elif kind == "missing":
            line = f"EDGE-MISS-{edge_number:04d} DEV-BG-04 空载 {BASE_TIME + edge_number * 311:.3f}"
        elif kind == "out_of_order":
            line = f"EDGE-OOO-{edge_number:04d} DEV-BG-05 正常运转 {rng.uniform(5, 30):.3f} {BASE_TIME - 3600 + edge_number:.3f}"
        else:
            line = f"EDGE-BAD-{edge_number:04d} only-three-fields"
        final_lines.append(line)
        edge_rows.append({"index": edge_number, "kind": kind, "line": line})
    return final_lines, edge_rows


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--length", type=int, required=True)
    parser.add_argument("--seed", type=int, default=2879)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--edge-count", type=int, default=96)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)

    records, events = generate_base(args.length, args.seed)
    shares = write_archive(args.out / "archive.txt", records)
    base_lines = [
        f"{r['id']} {r['device']} {r['state']} {r['duration']:.3f} {r['time']:.3f}"
        for r in records
    ]
    final_lines, edge_rows = inject_edge_rows(base_lines, args.seed, args.edge_count)
    (args.out / "segments.txt").write_text("\n".join(final_lines) + "\n", encoding="utf-8")

    with (args.out / "queries.txt").open("w", encoding="utf-8") as out:
        for event in events:
            out.write(f"{event['device']},{event['time']:.3f},{event['end']:.3f}\n")

    manifest = {
        "length": args.length,
        "seed": args.seed,
        "edge_count": args.edge_count,
        "states": STATES,
        "archive_shares": shares,
        "events": events,
        "edge_rows": edge_rows,
        "window_seconds": WINDOW_SECONDS,
    }
    (args.out / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8"
    )
    print(f"generated {len(final_lines)} lines ({args.length} base, {len(edge_rows)} edges) at {args.out}")
    print("archive shares:", {k: round(v, 6) for k, v in shares.items()})
    print(f"anomaly events: {len(events)}, devices: {len({e['device'] for e in events})}")


if __name__ == "__main__":
    main()
