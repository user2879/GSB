#!/usr/bin/env python3
"""Generate the maximum-scale deterministic seedlab stress fixture.

The profile targets the upper bound in the task: 200 batches, 365-day
spans, many sample-tier changes (including several per batch and late
changes), and many multi-gap interruptions.  It also includes zero,
late-full-germination, interruption, one-day and ordinary batches.

Only the Python standard library is required.
"""

from __future__ import annotations

import argparse
import csv
import json
import random
from pathlib import Path
from collections import defaultdict

TIERS = [20, 50, 100, 200, 500]
TEMPERATURES = [15, 20, 25, 30]


def binomial(rng: random.Random, trials: int, probability: float) -> int:
    return sum(1 for _ in range(trials) if rng.random() < probability)


def write_csv(path: Path, header: list[str], rows: list[list[object]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="") as handle:
        writer = csv.writer(handle, lineterminator="\n")
        writer.writerow(header)
        writer.writerows(rows)


def daily_coordinates(span: int = 365) -> list[int]:
    return list(range(1, span + 1))


def interrupted_coordinates(rng: random.Random, force_late: bool) -> tuple[list[int], list[dict[str, int]]]:
    gap_count = rng.randint(2, 5)
    gaps = [rng.randint(3, 12) for _ in range(gap_count)]
    observed_days = 365 - sum(gaps)
    if observed_days < 250:
        gaps = gaps[:2]
        observed_days = 365 - sum(gaps)

    positions: list[int] = []
    if force_late:
        positions.append(observed_days - rng.randint(2, 7))
    while len(positions) < len(gaps):
        position = rng.randint(5, max(6, observed_days - 25))
        if position not in positions:
            positions.append(position)
    positions = sorted(positions)
    gap_at_transition = {position: gap for position, gap in zip(positions, gaps)}

    coordinates = [1]
    current = 1
    events: list[dict[str, int]] = []
    for transition in range(observed_days - 1):
        gap = gap_at_transition.get(transition, 0)
        previous_day = current
        current += 1 + gap
        coordinates.append(current)
        if gap:
            events.append({
                "after_observation_index": transition + 1,
                "resume_day": current,
                "gap_days": gap,
                "previous_day": previous_day,
            })
    return coordinates, events


def shift_samples(rng: random.Random, force_late: bool) -> tuple[list[int], list[dict[str, int]]]:
    change_count = rng.randint(2, 4)
    positions = sorted(rng.sample(range(25, 360), change_count - (1 if force_late else 0)))
    if force_late:
        post_days = rng.randint(1, 8)
        positions.append(365 - post_days)
        positions = sorted(set(positions))

    current_tier = rng.choice(TIERS)
    samples = [current_tier] * 365
    events: list[dict[str, int]] = []
    for position in positions:
        choices = [tier for tier in TIERS if tier != current_tier]
        next_tier = rng.choice(choices)
        for index in range(position, 365):
            samples[index] = next_tier
        events.append({
            "change_observation_index": position + 1,
            "change_day": position + 1,
            "from_sample": current_tier,
            "to_sample": next_tier,
            "post_observation_days": 365 - position,
        })
        current_tier = next_tier
    return samples, events


def observation_rows(rng: random.Random, batch_id: str, coordinates: list[int],
                     samples: list[int], probability: float, *,
                     force_zero: bool = False, full_suffix: int = 0) -> list[list[object]]:
    rows: list[list[object]] = []
    for sequence, (day, sample) in enumerate(zip(coordinates, samples), start=1):
        if force_zero:
            count = 0
        elif full_suffix and sequence > len(coordinates) - full_suffix:
            count = sample
        else:
            count = binomial(rng, sample, probability)
        rows.append([
            batch_id, sequence, day, count, sample,
            rng.choice(TEMPERATURES),
        ])
    return rows


def generate(out: Path, seed: int) -> dict[str, object]:
    rng = random.Random(seed)
    out.mkdir(parents=True, exist_ok=True)
    observation_header = [
        "batch_id", "sequence", "storage_days", "germinated_count",
        "sample_size", "temperature_band",
    ]
    reference_header = ["batch_id", "reference_value", "category", "span_days"]

    observations: list[list[object]] = []
    references: list[list[object]] = []
    manifest_categories: dict[str, list[str]] = defaultdict(list)
    shift_manifest: list[dict[str, object]] = []
    interruption_manifest: list[dict[str, object]] = []

    def add(batch_id: str, category: str, reference: float, rows: list[list[object]]) -> None:
        manifest_categories[category].append(batch_id)
        references.append([batch_id, f"{reference:.6f}", category, 365 if category != "one_day" else 1])
        observations.extend(rows)

    for index in range(1, 13):
        batch_id = f"SZ{index:03d}"
        sample = rng.choice([20, 30, 50] if index <= 8 else [200, 500])
        samples = [sample] * 365
        add(batch_id, "zero", 0.0,
            observation_rows(rng, batch_id, daily_coordinates(), samples, 0.0, force_zero=True))

    for index in range(1, 17):
        batch_id = f"SL{index:03d}"
        sample = rng.choice([50, 100, 200])
        samples = [sample] * 365
        reference = rng.uniform(0.88, 0.995)
        suffix = rng.randint(5, 15)
        add(batch_id, "late_burst", reference,
            observation_rows(rng, batch_id, daily_coordinates(), samples, reference,
                            full_suffix=suffix))

    for index in range(1, 73):
        batch_id = f"SS{index:03d}"
        force_late = index >= 50
        samples, events = shift_samples(rng, force_late)
        reference = rng.uniform(0.08, 0.97)
        rows = observation_rows(rng, batch_id, daily_coordinates(), samples, reference)
        add(batch_id, "scale_shift", reference, rows)
        shift_manifest.append({"batch_id": batch_id, "events": events})

    for index in range(1, 61):
        batch_id = f"SI{index:03d}"
        force_late = index <= 12
        coordinates, gaps = interrupted_coordinates(rng, force_late)
        sample = rng.choice([50, 100, 200, 500])
        samples = [sample] * len(coordinates)
        reference = rng.uniform(0.08, 0.97)
        rows = observation_rows(rng, batch_id, coordinates, samples, reference)
        add(batch_id, "interruption", reference, rows)
        interruption_manifest.append({"batch_id": batch_id, "gaps": gaps})

    for index in range(1, 9):
        batch_id = f"SO{index:03d}"
        sample = rng.choice([200, 300, 500, 800, 1000])
        reference = rng.uniform(0.05, 0.98)
        count = binomial(rng, sample, reference)
        rows = [[batch_id, 1, 1, count, sample, rng.choice(TEMPERATURES)]]
        add(batch_id, "one_day", reference, rows)

    for index in range(1, 33):
        batch_id = f"SN{index:03d}"
        sample = rng.choice(TIERS)
        samples = [sample] * 365
        reference = rng.uniform(0.05, 0.98)
        add(batch_id, "normal", reference,
            observation_rows(rng, batch_id, daily_coordinates(), samples, reference))

    write_csv(out / "observations.csv", observation_header, observations)
    write_csv(out / "reference.csv", reference_header, references)
    manifest = {
        "seed": seed,
        "profile": "maximum-scale-200x365-dense-events",
        "batch_count": len(references),
        "observation_rows": len(observations),
        "categories": manifest_categories,
        "scale_shifts": shift_manifest,
        "interruptions": interruption_manifest,
    }
    (out / "stress_manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return manifest

def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--seed", type=int, default=20261211)
    args = parser.parse_args()
    manifest = generate(args.out, args.seed)
    print(f"generated stress fixture: {manifest['batch_count']} batches, "
          f"{manifest['observation_rows']} rows at {args.out}")
    print(f"shift batches={len(manifest['scale_shifts'])} "
          f"shift events={sum(len(item['events']) for item in manifest['scale_shifts'])}")
    print(f"interruption batches={len(manifest['interruptions'])} "
          f"gap events={sum(len(item['gaps']) for item in manifest['interruptions'])}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
