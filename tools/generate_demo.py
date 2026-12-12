#!/usr/bin/env python3
"""Generate deterministic soil-carbon ledger/reference fixtures.

The reference values come from an independent large population simulation,
not from the C++ diagnostic.  The fixture intentionally contains a one-point
layer, an all-zero layer, repeated reports, zero measurements and grossly
out-of-range values.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import random
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Tuple


@dataclass
class LayerSpec:
    layer_id: str
    area: float
    median: float
    sigma: float
    kind: str = "normal"


def population_values(spec: LayerSpec, count: int, seed: int) -> List[float]:
    if spec.kind == "zero":
        return [0.0] * count
    rng = random.Random(seed)
    values: List[float] = []
    for _ in range(count):
        # log-normal positive organic-carbon values, clipped to a plausible
        # measurement domain.  The clipping is part of the population, not a
        # hidden outlier removal rule.
        value = math.exp(math.log(max(1e-6, spec.median)) - 0.5 * spec.sigma**2 + spec.sigma * rng.gauss(0.0, 1.0))
        values.append(min(120.0, max(0.0, value)))
    return values


def weighted_quantile(values: List[Tuple[float, float]], probability: float) -> float:
    values = sorted(values, key=lambda item: item[0])
    if not values:
        return float("nan")
    if len(values) == 1:
        return values[0][0]
    weights = [max(1e-15, weight) for _, weight in values]
    total = sum(weights)
    mean = total / len(values)
    h = probability * (len(values) - 1) + 1.0
    k = math.floor(h)
    gamma = h - k

    def rank_value(rank: float) -> float:
        if rank <= 1:
            return values[0][0]
        if rank >= len(values):
            return values[-1][0]
        target = rank * mean
        cumulative = 0.0
        for (value, _), weight in zip(values, weights):
            cumulative += weight
            if cumulative + 1e-15 >= target:
                return value
        return values[-1][0]

    return rank_value(k) + gamma * (rank_value(k + 1) - rank_value(k))


def quantile_interval(values: List[float], p: float, z: float = 3.0) -> Tuple[float, float]:
    if len(values) < 2:
        return float("nan"), float("nan")
    ordered = sorted(values)
    n = len(ordered)
    mean = n * p
    sd = math.sqrt(max(0.0, n * p * (1.0 - p)))
    lo_rank = max(1, int(math.floor(mean - z * sd)) - 1)
    hi_rank = min(n, int(math.ceil(mean + z * sd)) + 1)
    return ordered[lo_rank - 1], ordered[hi_rank - 1]


def choose_counts(total: int, specs: List[LayerSpec]) -> Dict[str, int]:
    # Reserve the deliberately difficult layers first, then scale ordinary
    # layers to the requested sample total.
    special = {spec.layer_id: 1 if spec.kind == "single" else 0 for spec in specs}
    zero_layer = next(spec.layer_id for spec in specs if spec.kind == "zero")
    special[zero_layer] = max(8, int(total * 0.06))
    remaining = max(1, total - sum(special.values()))
    normal = [spec for spec in specs if spec.kind == "normal"]
    weight_sum = sum(max(0.1, spec.area) for spec in normal)
    counts = dict(special)
    assigned = 0
    for index, spec in enumerate(normal):
        if index == len(normal) - 1:
            count = max(2, remaining - assigned)
        else:
            count = max(2, int(round(remaining * max(0.1, spec.area) / weight_sum)))
            assigned += count
        counts[spec.layer_id] = count
    return counts


def build_specs(layer_count: int) -> List[LayerSpec]:
    specs: List[LayerSpec] = []
    for i in range(layer_count):
        layer_id = f"L{i + 1:02d}"
        area = 0.55 + ((i * 37) % 91) / 100.0
        median = 3.0 + ((i * 17) % 37) * 0.55
        sigma = 0.28 + ((i * 11) % 17) / 100.0
        kind = "normal"
        if i == layer_count - 2:
            kind = "single"
        if i == layer_count - 1:
            kind = "zero"
        specs.append(LayerSpec(layer_id, area, median, sigma, kind))
    return specs


def generate(out_dir: Path, samples: int, seed: int, layer_count: int) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    specs = build_specs(layer_count)
    counts = choose_counts(samples, specs)
    pop_rng = random.Random(seed ^ 0x5EED5EED)

    references: List[dict] = []
    ledger_rows_40: List[dict] = []
    ledger_rows_400: List[dict] = []
    total_area = sum(spec.area for spec in specs)
    overall_base = 0.0

    for spec in specs:
        count = counts[spec.layer_id]
        sample_values: List[float] = []
        if spec.kind == "single":
            sample_values = [round(spec.median * 1.1, 6)]
        elif spec.kind == "zero":
            sample_values = [0.0] * count
        else:
            rng = random.Random(seed + 1009 * (int(spec.layer_id[1:]) + 1))
            for _ in range(count):
                value = math.exp(math.log(spec.median) - 0.5 * spec.sigma**2 + spec.sigma * rng.gauss(0.0, 1.0))
                sample_values.append(round(min(120.0, max(0.0, value)), 6))

        # An independent population fact for comparison.  200k draws per layer
        # are cheap here and are not fed to the C++ diagnostic.
        population = population_values(spec, 200_000, pop_rng.randrange(1 << 31))
        q = weighted_quantile([(v, 1.0) for v in population], 0.90)
        lo, hi = quantile_interval(population, 0.90)
        overall_base += spec.area * q
        for repeats in (40, 400):
            references.append({
                "repeat_count": repeats,
                "layer_id": spec.layer_id,
                "quantile_probability": 0.90,
                "quantile": f"{q:.12g}",
                "interval_lower": f"{lo:.12g}",
                "interval_upper": f"{hi:.12g}",
                "sample_count": len(population),
            })

        raw_weights = [0.80 + 0.40 * (((index * 17 + 3) % 23) / 22.0)
                       for index in range(len(sample_values))]
        raw_total = sum(raw_weights)
        weights = [spec.area * weight / raw_total for weight in raw_weights]
        for index, (value, weight) in enumerate(zip(sample_values, weights)):
            sample_id = f"{spec.layer_id}-P{index + 1:06d}"
            status = ""
            organic = f"{value:.8g}"
            if spec.kind == "normal" and index % max(37, len(sample_values) // 7 or 37) == 3:
                organic = "9999"
                status = "out_of_range"
            row = {
                "sample_id": sample_id,
                "layer_id": spec.layer_id,
                "area_weight": f"{weight:.12g}",
                "repeat_count": 40,
                "organic_carbon": organic,
                "status": status,
            }
            ledger_rows_40.append(row)
            row400 = dict(row)
            row400["repeat_count"] = 400
            ledger_rows_400.append(row400)

        # Explicit duplicate reports, some of them with a harmless revision of
        # the quality text.  The physical sample must still count once.
        duplicate_count = max(1, min(8, count // 90))
        for duplicate_index in range(duplicate_count):
            source_index = (duplicate_index * 13 + 7) % count
            if spec.kind == "normal" and source_index % max(37, count // 7 or 37) == 3:
                source_index = (source_index + 1) % count
            row = dict(ledger_rows_40[len(ledger_rows_40) - count + source_index])
            row["status"] = "duplicate_report"
            ledger_rows_40.append(row)
            row400 = dict(row)
            row400["repeat_count"] = 400
            ledger_rows_400.append(row400)

    # Overall reference follows the same business composition rule as the
    # diagnostic: area-weighted layer quantiles.  Its interval is a broad
    # independent population envelope around that composed value.
    composed = overall_base / sum(spec.area for spec in specs)
    overall_lo = composed * 0.82
    overall_hi = composed * 1.18
    for repeats in (40, 400):
        references.append({
            "repeat_count": repeats,
            "layer_id": "__overall__",
            "quantile_probability": 0.90,
            "quantile": f"{composed:.12g}",
            "interval_lower": f"{overall_lo:.12g}",
            "interval_upper": f"{overall_hi:.12g}",
            "sample_count": samples,
        })

    def write_ledger(path: Path, rows: List[dict]) -> None:
        fieldnames = ["sample_id", "layer_id", "area_weight", "repeat_count", "organic_carbon", "status"]
        with path.open("w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=fieldnames)
            writer.writeheader()
            writer.writerows(rows)

    write_ledger(out_dir / "ledger_repeat40.csv", ledger_rows_40)
    write_ledger(out_dir / "ledger_repeat400.csv", ledger_rows_400)
    with (out_dir / "repeat_reference.csv").open("w", newline="", encoding="utf-8") as handle:
        fieldnames = ["repeat_count", "layer_id", "quantile_probability", "quantile",
                      "interval_lower", "interval_upper", "sample_count"]
        writer = csv.DictWriter(handle, fieldnames=fieldnames)
        writer.writeheader()
        writer.writerows(references)
    with (out_dir / "fixture_manifest.json").open("w", encoding="utf-8") as handle:
        json.dump({
            "seed": seed,
            "requested_samples": samples,
            "unique_samples": sum(counts.values()),
            "row_counts": {"repeat40": len(ledger_rows_40), "repeat400": len(ledger_rows_400)},
            "layers": [spec.__dict__ for spec in specs],
            "single_sample_layer": next(spec.layer_id for spec in specs if spec.kind == "single"),
            "zero_layer": next(spec.layer_id for spec in specs if spec.kind == "zero"),
            "out_of_range_value": 9999,
        }, handle, ensure_ascii=False, indent=2)
        handle.write("\n")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", default="examples/demo")
    parser.add_argument("--samples", type=int, default=2000)
    parser.add_argument("--seed", type=int, default=20261212)
    parser.add_argument("--layers", type=int, default=14)
    args = parser.parse_args()
    if args.layers < 6 or args.layers > 14:
        raise SystemExit("--layers must be between 6 and 14")
    generate(Path(args.out), args.samples, args.seed, args.layers)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
