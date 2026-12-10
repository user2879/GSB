#!/usr/bin/env python3
"""Generate deterministic seed-viability observations for seedlab-kernel.

The generator is intentionally self-contained (Python standard library only).
It creates a documented CSV contract plus a reference file and an expected
resample manifest.  It is a local acceptance fixture, not part of the C++
kernel's runtime dependency.
"""

from __future__ import annotations

import argparse
import csv
import json
import random
from pathlib import Path
from typing import Any

TIERS = [20, 50, 100, 200, 500]
TEMPERATURES = [15, 20, 25, 30]


def binomial(rng: random.Random, trials: int, probability: float) -> int:
    return sum(1 for _ in range(trials) if rng.random() < probability)


def write_csv(path: Path, header: list[str], rows: list[list[Any]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="") as handle:
        writer = csv.writer(handle, lineterminator="\n")
        writer.writerow(header)
        writer.writerows(rows)


def make_timeline(rng: random.Random, span: int, interruption: bool) -> tuple[list[int], list[int]]:
    extra_gaps: dict[int, int] = {}
    total_gap = 0
    if interruption and span >= 100:
        gap_count = rng.randint(1, 3)
        for _ in range(gap_count):
            extra = rng.randint(3, 12)
            position = rng.randint(5, max(6, span - 25))
            extra_gaps[position] = extra_gaps.get(position, 0) + extra
            total_gap += extra
    observed_count = max(8, span - total_gap)
    coordinates = [1]
    current = 1
    for index in range(observed_count - 1):
        current += 1 + extra_gaps.get(index, 0)
        coordinates.append(current)
    return coordinates, [extra_gaps.get(index, 0) for index in range(observed_count - 1)]


def generate(out: Path, batches: int, seed: int, max_span: int) -> dict[str, Any]:
    rng = random.Random(seed)
    out.mkdir(parents=True, exist_ok=True)

    observation_header = [
        "batch_id", "sequence", "storage_days", "germinated_count",
        "sample_size", "temperature_band",
    ]
    observation_rows: list[list[Any]] = []
    reference_rows: list[list[Any]] = []
    expected_resample: list[str] = []
    categories: dict[str, list[str]] = {
        "zero": [], "late_burst": [], "scale_shift": [],
        "interruption": [], "one_day": [], "normal": [],
    }
    shift_info: list[dict[str, Any]] = []
    span_by_batch: dict[str, int] = {}

    def add_batch(batch_id: str, category: str, span: int,
                   rows: list[dict[str, Any]], reference: float,
                   resample: bool = False) -> None:
        categories[category].append(batch_id)
        span_by_batch[batch_id] = span
        reference_rows.append([batch_id, f"{reference:.6f}", category, span])
        if resample:
            expected_resample.append(batch_id)
        for sequence, row in enumerate(rows, start=1):
            observation_rows.append([
                batch_id, sequence, row["day"], row["count"], row["sample"],
                row.get("temperature", rng.choice(TEMPERATURES)),
            ])

    def regular_rows(coords: list[int], samples: list[int], probability: float,
                     force_zero: bool = False, full_suffix: int = 0) -> list[dict[str, Any]]:
        rows: list[dict[str, Any]] = []
        for index, (day, sample) in enumerate(zip(coords, samples)):
            if force_zero:
                count = 0
            elif full_suffix and index >= len(coords) - full_suffix:
                count = sample
            else:
                count = binomial(rng, sample, probability)
            rows.append({"day": day, "count": count, "sample": sample})
        return rows

    zero_count = min(12, max(2, batches // 15))
    late_count = min(12, max(2, batches // 15))
    shift_count = min(40, max(4, batches // 5))
    interruption_count = min(28, max(3, batches // 7))
    one_day_count = min(10, max(1, batches // 18))
    special_count = zero_count + late_count + shift_count + interruption_count + one_day_count
    normal_count = max(1, batches - special_count)

    for index in range(zero_count):
        batch_id = f"BZ{index + 1:03d}"
        span = rng.choice([90, 120, 180, 240, 365])
        coords, _ = make_timeline(rng, span, False)
        sparse = index < max(2, zero_count - 4)
        sample = rng.choice([20, 30, 50] if sparse else [200, 500])
        samples = [sample] * len(coords)
        reference = 0.0 if index % 4 else rng.uniform(0.0, 0.0015)
        rows = regular_rows(coords, samples, reference, force_zero=True)
        add_batch(batch_id, "zero", span, rows, reference, resample=sparse)

    for index in range(late_count):
        batch_id = f"BL{index + 1:03d}"
        span = rng.choice([90, 120, 180, 240, 365])
        coords, _ = make_timeline(rng, span, False)
        sample = rng.choice([50, 100, 200])
        samples = [sample] * len(coords)
        reference = rng.uniform(0.88, 0.995)
        suffix = rng.randint(5, min(15, max(5, len(coords) // 10)))
        rows = regular_rows(coords, samples, reference, full_suffix=suffix)
        add_batch(batch_id, "late_burst", span, rows, reference)

    for index in range(shift_count):
        batch_id = f"BS{index + 1:03d}"
        late_shift = index >= shift_count - max(8, shift_count // 3)
        span = rng.choice([90, 120, 180, 240, 300, 365])
        coords, gaps = make_timeline(rng, span, rng.random() < 0.25)
        m = len(coords)
        post_days = rng.randint(1, 8) if late_shift else rng.randint(12, 35)
        change = max(5, m - post_days)
        low_tiers = [20, 50, 100]
        high_tiers = [100, 200, 500]
        before_tier = rng.choice(low_tiers)
        after_tier = rng.choice([tier for tier in high_tiers if tier != before_tier])
        if rng.random() < 0.2:
            before_tier, after_tier = after_tier, before_tier
        samples = [before_tier if i < change else after_tier for i in range(m)]
        reference = rng.uniform(0.08, 0.97)
        rows = regular_rows(coords, samples, reference)
        resample = late_shift or (post_days < 10) or (post_days * after_tier < 200)
        add_batch(batch_id, "scale_shift", span, rows, reference, resample=resample)
        shift_info.append({
            "batch_id": batch_id,
            "change_observation_index": change + 1,
            "change_day": coords[change],
            "before_sample": before_tier,
            "after_sample": after_tier,
            "post_observation_days": m - change,
            "expected_resample": resample,
            "gaps": gaps,
        })

    for index in range(interruption_count):
        batch_id = f"BI{index + 1:03d}"
        span = rng.choice([120, 180, 240, 300, 365])
        coords, gaps = make_timeline(rng, span, True)
        sample = rng.choice([50, 100, 200, 500])
        samples = [sample] * len(coords)
        reference = rng.uniform(0.08, 0.97)
        rows = regular_rows(coords, samples, reference)
        add_batch(batch_id, "interruption", span, rows, reference)

    for index in range(one_day_count):
        batch_id = f"BO{index + 1:03d}"
        reference = rng.uniform(0.05, 0.98)
        sample = rng.choice([200, 300, 500, 800, 1000])
        count = binomial(rng, sample, reference)
        rows = [{"day": 1, "count": count, "sample": sample}]
        add_batch(batch_id, "one_day", 1, rows, reference, resample=True)

    span_plan = [90] * 16 + [120] * 10 + [180] * 14 + [270] * 12 + [365] * 16
    while len(span_plan) < normal_count:
        span_plan.append(rng.choice([90, 150, 210, 300, 365]))
    rng.shuffle(span_plan)
    for index in range(normal_count):
        batch_id = f"BN{index + 1:03d}"
        span = min(max_span, span_plan[index])
        coords, _ = make_timeline(rng, span, False)
        sample = rng.choice(TIERS)
        samples = [sample] * len(coords)
        reference = rng.uniform(0.05, 0.98)
        rows = regular_rows(coords, samples, reference)
        add_batch(batch_id, "normal", span, rows, reference)

    write_csv(out / "observations.csv", observation_header, observation_rows)
    write_csv(out / "reference.csv",
              ["batch_id", "reference_value", "category", "span_days"], reference_rows)
    (out / "expected_resample.txt").write_text("\n".join(expected_resample) + "\n",
                                                encoding="utf-8")
    manifest = {
        "seed": seed,
        "batch_count": len(reference_rows),
        "observation_rows": len(observation_rows),
        "categories": categories,
        "expected_resample": expected_resample,
        "scale_shifts": shift_info,
        "span_by_batch": span_by_batch,
        "schema": {
            "observations": observation_header,
            "reference": ["batch_id", "reference_value", "category", "span_days"],
        },
    }
    (out / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                                        encoding="utf-8")
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--batches", type=int, default=180)
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--max-span", type=int, default=365)
    args = parser.parse_args()
    manifest = generate(args.out, args.batches, args.seed, args.max_span)
    print(f"generated {manifest['batch_count']} batches and "
          f"{manifest['observation_rows']} rows in {args.out}")
    print(f"expected resample batches: {len(manifest['expected_resample'])}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
