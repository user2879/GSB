#!/usr/bin/env python3
"""Generate deterministic cosmic-ray detector ledgers.

The generator is intentionally independent from the C++ runtime.  It covers the
edge structures named in the task: containment, partial overlap, mixed length
units, sub-second truncation, missing flags, zero/one-event windows, dead-time
events, and an extreme-energy count outlier.
"""

from __future__ import annotations

import argparse
import bisect
import csv
import json
import math
import random
from dataclasses import dataclass
from pathlib import Path


@dataclass
class Window:
    window_id: str
    period_id: str
    start: float
    end: float
    length: float
    unit: str
    threshold: str
    weather: str
    missing: bool = False
    truncated: bool = False


def union_intervals(intervals: list[tuple[float, float]]) -> list[tuple[float, float]]:
    if not intervals:
        return []
    ordered = sorted(intervals)
    merged: list[list[float]] = [[ordered[0][0], ordered[0][1]]]
    for start, end in ordered[1:]:
        if start <= merged[-1][1] + 1e-12:
            merged[-1][1] = max(merged[-1][1], end)
        else:
            merged.append([start, end])
    return [(a, b) for a, b in merged if b > a]


def sample_union(rng: random.Random, buckets: list[tuple[float, float, float]]) -> float:
    total = buckets[-1][2]
    pick = rng.random() * total
    index = bisect.bisect_left([b[2] for b in buckets], pick)
    if index >= len(buckets):
        index = len(buckets) - 1
    start, end, _ = buckets[index]
    previous = buckets[index - 1][2] if index > 0 else 0.0
    return start + (pick - previous) / max(end - start, 1e-12) * (end - start)


def format_time(value: float) -> str:
    return f"{value:.9f}".rstrip("0").rstrip(".")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True)
    parser.add_argument("--events", type=int, default=400000)
    parser.add_argument("--windows", type=int, default=2000)
    parser.add_argument("--window-seconds", type=float, default=60.0)
    parser.add_argument("--unit-mode", choices=["sec", "min", "mixed"], default="mixed")
    parser.add_argument("--seed", type=int, default=20261212)
    args = parser.parse_args()

    if args.events < 100 or args.windows < 20:
        raise SystemExit("need at least 100 events and 20 windows")
    if args.window_seconds <= 0:
        raise SystemExit("window length must be positive")

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    rng = random.Random(args.seed)

    period_count = max(10, args.windows // 10)
    period_count = min(period_count, args.windows // 2)
    counts = [args.windows // period_count] * period_count
    for i in range(args.windows % period_count):
        counts[i] += 1

    zero_periods = {period_count - 5, period_count - 4}
    one_periods = {period_count - 3, period_count - 2}
    outlier_period = period_count - 1
    normal_periods = [
        p for p in range(period_count)
        if p not in zero_periods and p not in one_periods and p != outlier_period
    ]
    if not normal_periods:
        raise SystemExit("not enough periods for edge cases")

    windows: list[Window] = []
    period_windows: list[list[Window]] = []
    period_base: list[float] = []
    cursor = 1_700_000_000.0
    window_counter = 0
    length = args.window_seconds
    step = length * 0.85

    for p in range(period_count):
        base = cursor
        period_base.append(base)
        span = max(length * 1.5, (counts[p] - 1) * step + length)
        cursor += span + 10_000.0
        local: list[Window] = []
        for j in range(counts[p]):
            start = base + j * step
            end = start + length
            local.append(Window("", f"P{p + 1:06d}", start, end, length, "s",
                                f"T{j % 4 + 1}", "CLEAR"))

        # Force an unambiguous containment: window 1 lies wholly inside window 0.
        if len(local) >= 2 and (p % 5 == 0 or p == outlier_period):
            inner_start = local[0].start + length * 0.25
            local[1].start = inner_start
            local[1].end = inner_start + length * 0.60
            local[1].length = local[1].end - local[1].start

        for j, window in enumerate(local):
            window_counter += 1
            window.window_id = f"W{window_counter:07d}"
            global_index = window_counter - 1
            if global_index % 67 == 0:
                window.missing = True
                window.weather = "MANUAL_MISSING" if global_index % 2 else "MISSING"
            elif global_index % 89 == 0:
                window.truncated = True
                window.start += 0.125
                window.end += 0.125
            elif j % 9 == 0:
                window.weather = "CLOUDY"
            elif j % 11 == 0:
                window.weather = "RAIN"

            if args.unit_mode == "min":
                window.unit = "min"
                window.length = length / 60.0
            elif args.unit_mode == "sec":
                window.unit = "s"
                window.length = length
            else:
                if j % 3 == 0:
                    window.unit = "min"
                    window.length = length / 60.0
                elif j % 3 == 1:
                    window.unit = "s"
                    window.length = length
                else:
                    # Deliberately inconsistent registration: the number is in
                    # seconds but the unit says minutes.  The interval is the
                    # authoritative exposure boundary.
                    window.unit = "min"
                    window.length = length

        period_windows.append(local)
        windows.extend(local)

    # Exactly one nested pair/period counts as a fully-covered window by design.
    one_event_count = len(one_periods)
    outlier_events = min(max(2000, args.events // 100), max(0, args.events // 8))
    remaining = args.events - one_event_count - outlier_events
    if remaining < 0:
        raise SystemExit("event budget is too small for requested edge cases")

    normal_union: dict[int, list[tuple[float, float]]] = {}
    normal_lengths: dict[int, float] = {}
    for p in normal_periods:
        intervals = [
            (w.start, w.end) for w in period_windows[p]
            if not w.missing and not w.truncated and w.end > w.start
        ]
        merged = union_intervals(intervals)
        normal_union[p] = merged
        normal_lengths[p] = sum(b - a for a, b in merged)
    total_normal_length = sum(normal_lengths.values())
    if total_normal_length <= 0:
        raise SystemExit("no usable normal-period intervals")

    allocation: dict[int, int] = {}
    assigned = 0
    for p in normal_periods:
        amount = int(remaining * normal_lengths[p] / total_normal_length)
        allocation[p] = amount
        assigned += amount
    for p in normal_periods:
        if assigned >= remaining:
            break
        allocation[p] += 1
        assigned += 1
    while assigned < remaining:
        allocation[normal_periods[assigned % len(normal_periods)]] += 1
        assigned += 1

    energy_bins = ("LOW", "MID", "HIGH")
    events: list[tuple[int, float, str, bool]] = []
    for p in normal_periods:
        buckets: list[tuple[float, float, float]] = []
        running = 0.0
        for start, end in normal_union[p]:
            running += end - start
            buckets.append((start, end, running))
        for _ in range(allocation[p]):
            arrival = sample_union(rng, buckets)
            deadtime = rng.random() < 0.015
            events.append((p, arrival, energy_bins[rng.randrange(3)], deadtime))

    # One-event periods: all other windows are genuine zero-event windows.
    for p in sorted(one_periods):
        eligible = [w for w in period_windows[p] if not w.missing and not w.truncated]
        target = eligible[0] if eligible else period_windows[p][0]
        events.append((p, (target.start + target.end) / 2.0, "MID", False))

    # Extreme-energy/count outlier that must be isolated from the headline rate.
    outlier_windows = [
        w for w in period_windows[outlier_period] if not w.missing and not w.truncated
    ]
    target = outlier_windows[1] if len(outlier_windows) > 1 else outlier_windows[0]
    for i in range(outlier_events):
        fraction = (i + 0.5) / max(1, outlier_events)
        arrival = target.start + fraction * (target.end - target.start)
        events.append((outlier_period, arrival, "EXTREME", i % 23 == 0))

    rng.shuffle(events)

    windows_path = out / "windows.csv"
    with windows_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow([
            "window_id", "period_id", "start_time", "end_time", "window_length",
            "length_unit", "trigger_threshold", "weather_flag",
        ])
        for w in windows:
            writer.writerow([
                w.window_id, w.period_id, format_time(w.start), format_time(w.end),
                format_time(w.length), w.unit, w.threshold, w.weather,
            ])

    events_path = out / "events.csv"
    with events_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow([
            "event_id", "arrival_time", "period_id", "energy_bin", "deadtime",
        ])
        for index, (p, arrival, energy, deadtime) in enumerate(events, 1):
            writer.writerow([
                f"E{index:09d}", format_time(arrival), f"P{p + 1:06d}", energy,
                "true" if deadtime else "false",
            ])

    manifest = {
        "events": args.events,
        "windows": len(windows),
        "periods": period_count,
        "window_seconds": length,
        "unit_mode": args.unit_mode,
        "zero_event_periods": [f"P{p + 1:06d}" for p in sorted(zero_periods)],
        "one_event_periods": [f"P{p + 1:06d}" for p in sorted(one_periods)],
        "outlier_period": f"P{outlier_period + 1:06d}",
        "outlier_window": target.window_id,
        "missing_windows": sum(w.missing for w in windows),
        "truncated_windows": sum(w.truncated for w in windows),
        "nested_periods": [
            f"P{p + 1:06d}" for p in range(period_count)
            if len(period_windows[p]) >= 2 and (p % 5 == 0 or p == outlier_period)
        ],
        "seed": args.seed,
    }
    (out / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    print(json.dumps(manifest, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
