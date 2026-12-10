#!/usr/bin/env python3
"""Generate deterministic diffraction-filter corpora and boundary/error cases."""

from __future__ import annotations

import argparse
import json
import math
import random
from pathlib import Path
from typing import Iterable


def reflection(reflection_id: str, position: float, sigma: float, amplitude: float) -> dict:
    return {
        "reflection_id": reflection_id,
        "geometry": {
            "position": position,
            "sigma": sigma,
            "amplitude": amplitude,
        },
    }


def make_intensities(rng: random.Random, length: int) -> list[float]:
    values = [0.0] * length
    peak_count = max(3, length // 41)
    for _ in range(peak_count):
        center = rng.uniform(2.0, length - 2.0)
        sigma = rng.uniform(0.7, 2.8)
        amplitude = rng.uniform(4.0, 120.0)
        first = max(0, math.floor(center - 8.0 * sigma))
        last = min(length - 1, math.ceil(center + 8.0 * sigma))
        for index in range(first, last + 1):
            t = (index - center) / sigma
            values[index] += amplitude * math.exp(-0.5 * t * t)
    for i in range(length):
        values[i] += rng.random() * 0.01
    return values


def make_candidates(rng: random.Random, length: int, count: int) -> list[dict]:
    result = []
    for i in range(count):
        position = rng.uniform(-2.0, length + 1.0)
        sigma = rng.uniform(0.65, 2.6)
        amplitude = rng.uniform(1.0, 100.0)
        result.append(reflection(f"r{i:04d}", position, sigma, amplitude))
    return result


def base_record(index_id: str, intensities: list[float], candidates: list[dict], *,
                top_k: int | None = None, wavelength: float = 1.5406) -> dict:
    record = {
        "index_id": index_id,
        "intensities": intensities,
        "metadata": {
            "axis_start": 0.0,
            "axis_step": 1.0,
            "profile_sigma_bins": 1.2,
            "wavelength": wavelength,
        },
        "candidates": candidates,
    }
    if top_k is not None:
        record["top_k"] = top_k
    return record


def generate(indices: int, candidates: int, length: int, seed: int, *,
             include_invalid: bool, per_record_top_k: bool) -> Iterable[dict]:
    rng = random.Random(seed)
    invalid_slots = 5 if include_invalid and indices >= 10 else 0
    boundary_slots = min(12, max(3, indices // 20)) if indices >= 8 else 0
    boundary_slots = min(boundary_slots, max(0, indices - invalid_slots))
    normal_count = indices - invalid_slots - boundary_slots

    for i in range(normal_count):
        n = length
        if normal_count > 6 and i % 5 == 0:
            n = max(64, min(4096, length + rng.choice([-128, -64, 64, 128])))
        record_top_k = max(1, min(candidates, 8 + (i % 9))) if per_record_top_k else None
        yield base_record(
            f"idx-{i:04d}",
            make_intensities(rng, n),
            make_candidates(rng, n, candidates),
            top_k=record_top_k,
        )

    for i in range(boundary_slots):
        kind = i % 3
        index_id = f"boundary-{kind}-{i:03d}"
        chosen_length = length
        candidate_list = make_candidates(rng, chosen_length, candidates)
        if kind == 0:
            intensities = [0.0] * chosen_length
        elif kind == 1:
            palette = [0.0, 3.25, 11.5, 27.0]
            intensities = [palette[(j * 7 + i) % len(palette)] for j in range(chosen_length)]
        else:
            intensities = [0.0] * chosen_length
            intensities[chosen_length // 2] = 100.0
        yield base_record(index_id, intensities, candidate_list)

    if invalid_slots:
        candidate_list = make_candidates(rng, length, candidates)
        invalid_records = [
            base_record("invalid-length-short", [0.0] * 63, candidate_list),
            base_record("invalid-length-long", [0.0] * 4097, candidate_list),
            base_record("invalid-nonfinite", [float("nan")] + [0.0] * (length - 1), candidate_list),
        ]
        missing_geometry = [dict(item) for item in candidate_list]
        missing_geometry[0].pop("geometry", None)
        invalid_records.append(base_record("invalid-missing-geometry", [1.0] * length,
                                           missing_geometry))
        invalid_records.append(base_record("invalid-empty-geometry", [1.0] * length,
                                           candidate_list[:1] + ["not-an-object"]))
        for record in invalid_records[:invalid_slots]:
            yield record


def write_jsonl(path: Path, records: Iterable[dict]) -> None:
    with path.open("w", encoding="utf-8") as handle:
        for record in records:
            handle.write(json.dumps(record, ensure_ascii=False, allow_nan=True,
                                    separators=(",", ":")))
            handle.write("\n")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True,
                        help="Directory for corpus.jsonl")
    parser.add_argument("--indices", type=int, default=120)
    parser.add_argument("--candidates", type=int, default=400)
    parser.add_argument("--length", type=int, default=512)
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--no-invalid", action="store_true")
    parser.add_argument("--record-top-k", action="store_true")
    args = parser.parse_args()

    if args.indices < 1 or args.candidates < 1 or not 64 <= args.length <= 4096:
        raise SystemExit("indices/candidates must be positive and length in [64, 4096]")
    args.output.mkdir(parents=True, exist_ok=True)
    write_jsonl(
        args.output / "corpus.jsonl",
        generate(args.indices, args.candidates, args.length, args.seed,
                 include_invalid=not args.no_invalid,
                 per_record_top_k=args.record_top_k),
    )


if __name__ == "__main__":
    main()
