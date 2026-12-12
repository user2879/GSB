#!/usr/bin/env python3
"""Independent per-window reference calculator for the cosmic-rate ledger."""

from __future__ import annotations

import argparse
import bisect
import csv
import math
from collections import defaultdict
from pathlib import Path


def parse_time(value: str) -> tuple[float, bool] | None:
    text = value.strip()
    if not text:
        return None
    try:
        number = float(text)
    except ValueError:
        try:
            import datetime as dt
            parsed = dt.datetime.fromisoformat(text.replace("Z", "+00:00"))
            number = parsed.timestamp()
        except Exception:
            return None
    fractional = abs(number - round(number)) > 1e-9
    return number, fractional


def missing_flag(value: str) -> bool:
    text = value.strip().lower()
    tokens = (
        "missing", "manual", "缺测", "人工", "invalid", "bad", "fail",
        "unusable", "maintenance", "void", "lost", "不可用", "无效", "异常",
    )
    return any(token in text for token in tokens)


def truthy(value: str) -> bool:
    text = value.strip().lower()
    return text in {"1", "true", "yes", "y", "t", "in", "dead", "deadtime", "死时间", "是"}


def make_segments(windows: list[dict]) -> tuple[list[tuple[float, float, int]], list[float]]:
    if not windows:
        return [], []
    boundaries: list[tuple[float, bool, int]] = []
    for index, window in enumerate(windows):
        boundaries.append((window["start"], False, index))
        boundaries.append((window["end"], True, index))
    boundaries.sort(key=lambda item: (item[0], not item[1], item[2]))
    active: set[tuple[float, float, int]] = set()
    segments: list[tuple[float, float, int]] = []
    exposure = [0.0] * len(windows)
    pos = 0
    while pos < len(boundaries):
        at = boundaries[pos][0]
        end_pos = pos
        while end_pos < len(boundaries) and abs(boundaries[end_pos][0] - at) <= 1e-12:
            end_pos += 1
        for i in range(pos, end_pos):
            if boundaries[i][1]:
                _, _, index = boundaries[i]
                window = windows[index]
                active.discard((window["end"] - window["start"], window["start"], index))
        for i in range(pos, end_pos):
            if not boundaries[i][1]:
                _, _, index = boundaries[i]
                window = windows[index]
                active.add((window["end"] - window["start"], window["start"], index))
        next_at = boundaries[end_pos][0] if end_pos < len(boundaries) else at
        if next_at > at and active:
            _, _, owner = min(active)
            duration = next_at - at
            exposure[owner] += duration
            if segments and segments[-1][2] == owner and abs(segments[-1][1] - at) <= 1e-12:
                segments[-1] = (segments[-1][0], next_at, owner)
            else:
                segments.append((at, next_at, owner))
        pos = end_pos
    return segments, exposure


def locate(segments: list[tuple[float, float, int]], value: float) -> int | None:
    if not segments:
        return None
    starts = [segment[0] for segment in segments]
    index = bisect.bisect_right(starts, value) - 1
    if index < 0:
        return None
    start, end, owner = segments[index]
    return owner if start <= value < end else None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--windows", required=True)
    parser.add_argument("--events", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    windows_by_period: dict[str, list[dict]] = defaultdict(list)
    window_rows: list[dict] = []
    with Path(args.windows).open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            start = parse_time(row["start_time"])
            end = parse_time(row["end_time"])
            if start is None or end is None or end[0] <= start[0]:
                usable = False
                start_value = start[0] if start else float("nan")
                end_value = end[0] if end else float("nan")
                truncated = False
            else:
                start_value, start_frac = start
                end_value, end_frac = end
                truncated = start_frac or end_frac
                usable = not missing_flag(row.get("weather_flag", "")) and not truncated
            item = {
                "window_id": row["window_id"],
                "period_id": row["period_id"],
                "start": start_value,
                "end": end_value,
                "usable": usable,
            }
            window_rows.append(item)
            if usable:
                windows_by_period[row["period_id"]].append(item)

    segments_by_period: dict[str, list[tuple[float, float, int]]] = {}
    exposure_by_id: dict[str, float] = defaultdict(float)
    owner_window_by_period: dict[str, list[dict]] = {}
    for period_id, windows in windows_by_period.items():
        segments, exposure = make_segments(windows)
        segments_by_period[period_id] = segments
        owner_window_by_period[period_id] = windows
        for index, window in enumerate(windows):
            exposure_by_id[window["window_id"]] += exposure[index]

    global_windows = [w for w in window_rows if w["usable"]]
    global_segments, _ = make_segments(global_windows)

    counts = defaultdict(int)
    with Path(args.events).open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            parsed = parse_time(row["arrival_time"])
            if parsed is None or truthy(row.get("deadtime", "")):
                continue
            value = parsed[0]
            period_id = row["period_id"].strip()
            owner: int | None = None
            if period_id in segments_by_period:
                owner = locate(segments_by_period[period_id], value)
                windows = owner_window_by_period[period_id]
            else:
                owner = locate(global_segments, value)
                windows = global_windows
            if owner is not None:
                counts[windows[owner]["window_id"]] += 1

    output_path = Path(args.out)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    with output_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow([
            "window_id", "reference_event_rate", "reference_effective_exposure",
            "estimable",
        ])
        for window in window_rows:
            window_id = window["window_id"]
            exposure = exposure_by_id.get(window_id, 0.0)
            usable = exposure > 1e-12
            rate = counts[window_id] / exposure if usable else 0.0
            writer.writerow([
                window_id, f"{rate:.15g}", f"{exposure:.15g}", 1 if usable else 0,
            ])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
