#!/usr/bin/env python3
"""Generate deterministic strain batches and an independent reference result.

The reference implementation deliberately does not call or link the C++ core.
It uses merged interval unions plus binary search, a separate algorithm from the
engine's target walks, so agreement is meaningful rather than tautological.
"""

from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import os
import random
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, Sequence


MASK64 = (1 << 64) - 1
MAX_COORD = 2_000_000_000


class Lcg64:
    def __init__(self, seed: int) -> None:
        self.state = seed & MASK64

    def next_u64(self) -> int:
        self.state = (self.state * 6364136223846793005 + 1442695040888963407) & MASK64
        return self.state

    def randrange(self, stop: int) -> int:
        if stop <= 0:
            return 0
        return self.next_u64() % stop

    def choice(self, seq: Sequence):
        return seq[self.randrange(len(seq))]


def splitmix64(value: int) -> int:
    value = (value + 0x9E3779B97F4A7C15) & MASK64
    value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9 & MASK64
    value = (value ^ (value >> 27)) * 0x94D049BB133111EB & MASK64
    return (value ^ (value >> 31)) & MASK64


@dataclass(frozen=True)
class Interval:
    start: int
    end: int
    strand: str
    interval_id: str


@dataclass(frozen=True)
class Target:
    start: int
    end: int
    strand: str
    target_id: str


@dataclass(frozen=True)
class TargetSet:
    medium: str
    condition_version: str
    target_version: str
    targets: tuple[Target, ...]


@dataclass(frozen=True)
class StrainSpec:
    strain_id: str
    medium: str
    intervals: tuple[Interval, ...]


@dataclass(frozen=True)
class TierConfig:
    name: str
    strain_count: int
    intervals_per_strain: int
    media: tuple[tuple[str, int], ...]


TIERS = {
    "tiny": TierConfig("tiny", 16, 8, (("MEA-SMALL", 16),)),
    "medium": TierConfig(
        "medium", 300, 128, (("MEA-MEDIUM", 64), ("PDA-MEDIUM", 64))
    ),
    "large": TierConfig(
        "large",
        1200,
        512,
        (("MEA-LARGE", 256), ("PDA-LARGE", 256), ("YPD-LARGE", 256)),
    ),
}


def merge_spans(spans: Iterable[tuple[int, int]]) -> list[tuple[int, int]]:
    ordered = sorted(spans)
    merged: list[tuple[int, int]] = []
    for start, end in ordered:
        if not merged or start > merged[-1][1]:
            merged.append((start, end))
        elif end > merged[-1][1]:
            merged[-1] = (merged[-1][0], end)
    return merged


def overlaps_union(
    union: Sequence[tuple[int, int]], union_ends: Sequence[int], start: int, end: int
) -> bool:
    index = bisect.bisect_left(union_ends, start)
    return index < len(union) and union[index][0] <= end


def unique_intervals(intervals: Sequence[Interval]) -> list[Interval]:
    seen: set[tuple[int, int, str]] = set()
    unique: list[Interval] = []
    for item in intervals:
        key = (item.start, item.end, item.strand)
        if key not in seen:
            seen.add(key)
            unique.append(item)
    return unique


def classify(intervals: Sequence[Interval], unique_count: int) -> str:
    if not intervals:
        return "empty_intervals"
    if len(intervals) == 1:
        return "single_interval"
    if unique_count < len(intervals):
        return "all_duplicate_intervals" if unique_count == 1 else "duplicate_intervals"
    return "normal"


def reference_for_strain(
    strain: StrainSpec, target_sets: dict[str, TargetSet]
) -> dict[str, object]:
    targets = target_sets.get(strain.medium)
    unique = unique_intervals(strain.intervals)
    status = classify(strain.intervals, len(unique))
    if targets is None:
        return {
            "strain_id": strain.strain_id,
            "medium": strain.medium,
            "status": status,
            "registered_interval_count": len(strain.intervals),
            "unique_interval_count": len(unique),
            "target_condition_found": False,
            "condition_version": "",
            "target_version": "",
            "intersection_cardinality": 0,
            "candidate_target_ids": [],
            "candidate_interval_ids": [],
        }

    query_union = merge_spans((item.start, item.end) for item in unique)
    query_ends = [end for _, end in query_union]
    candidate_targets = {
        target.target_id
        for target in targets.targets
        if overlaps_union(query_union, query_ends, target.start, target.end)
    }

    target_union = merge_spans((item.start, item.end) for item in targets.targets)
    target_ends = [end for _, end in target_union]
    candidate_intervals = {
        item.interval_id
        for item in strain.intervals
        if overlaps_union(target_union, target_ends, item.start, item.end)
    }

    return {
        "strain_id": strain.strain_id,
        "medium": strain.medium,
        "status": status,
        "registered_interval_count": len(strain.intervals),
        "unique_interval_count": len(unique),
        "target_condition_found": True,
        "condition_version": targets.condition_version,
        "target_version": targets.target_version,
        "intersection_cardinality": len(candidate_targets),
        "candidate_target_ids": sorted(candidate_targets),
        "candidate_interval_ids": sorted(candidate_intervals),
    }


def generate_target_set(medium: str, count: int, seed: int) -> TargetSet:
    rng = Lcg64(seed)
    step = MAX_COORD // max(count, 1)
    targets: list[Target] = []
    for index in range(count):
        base = index * step
        start = min(MAX_COORD - 2, base + rng.randrange(max(step * 7 // 10, 1)))
        target_length = 20_000 + rng.randrange(max(step // 2, 30_000))
        end = min(MAX_COORD, start + target_length)
        strand = "+-" [rng.randrange(2)]
        targets.append(Target(start, end, strand, f"{medium}_T{index:04d}"))
    return TargetSet(
        medium=medium,
        condition_version=f"{medium}@condition-v7",
        target_version=f"{medium}@target-set-r11",
        targets=tuple(targets),
    )


def generate_normal_strain(
    global_index: int,
    interval_count: int,
    media: Sequence[TargetSet],
    seed: int,
) -> StrainSpec:
    medium_index = global_index % len(media)
    targets = media[medium_index]
    rng = Lcg64(splitmix64(seed ^ (global_index * 0x9E3779B97F4A7C15)))
    intervals: list[Interval] = []
    seen: set[tuple[int, int, str]] = set()
    while len(intervals) < interval_count:
        if rng.randrange(100) < 55:
            target = rng.choice(targets.targets)
            target_span = max(target.end - target.start, 1)
            max_left_shift = min(max(target.start, 0), target_span)
            start = target.start - rng.randrange(max_left_shift + 1)
            length = 1 + rng.randrange(max(target_span * 2, 2))
            end = start + length
            start = max(0, start)
            end = min(MAX_COORD, end)
        else:
            start = rng.randrange(MAX_COORD)
            end = min(MAX_COORD, start + 1 + rng.randrange(2_000_000))
        strand = "+-" [rng.randrange(2)]
        key = (start, end, strand)
        if key in seen:
            continue
        seen.add(key)
        interval_index = len(intervals)
        intervals.append(
            Interval(
                start=start,
                end=end,
                strand=strand,
                interval_id=f"G{global_index:06d}_{interval_index:04d}",
            )
        )
    return StrainSpec(
        strain_id=f"S{global_index:06d}",
        medium=targets.medium,
        intervals=tuple(intervals),
    )


def edge_strains() -> tuple[TargetSet, list[StrainSpec]]:
    medium = "MEA-EDGE"
    rng = Lcg64(0xED6E2026)
    targets: list[Target] = []
    for index in range(16):
        start = 100_000 + index * 4_000_000 + rng.randrange(300_000)
        end = start + 150_000 + rng.randrange(600_000)
        targets.append(Target(start, end, "+-" [index % 2], f"EDGE_T{index:03d}"))
    target_set = TargetSet(
        medium=medium,
        condition_version="MEA-EDGE@condition-v1",
        target_version="MEA-EDGE@target-set-r1",
        targets=tuple(targets),
    )

    def hit_interval(index: int, target_index: int) -> Interval:
        target = targets[target_index]
        return Interval(
            start=target.start + 1000 + index,
            end=target.end - 1000 - index,
            strand="+-"[index % 2],
            interval_id=f"EDGE_HIT_{index:02d}",
        )

    def miss_interval(index: int) -> Interval:
        start = MAX_COORD - 100_000 - index * 10_000
        return Interval(start, start + 5_000, "+-"[index % 2], f"EDGE_MISS_{index:02d}")

    broad_hit = Interval(
        start=targets[0].start,
        end=targets[-1].end,
        strand=".",
        interval_id="EDGE_BROAD",
    )
    broad_miss = miss_interval(99)

    strains = [
        StrainSpec("E00_EMPTY", medium, ()),
        StrainSpec("E01_SINGLE_HIT", medium, (hit_interval(1, 3),)),
        StrainSpec("E02_SINGLE_MISS", medium, (miss_interval(2),)),
        StrainSpec(
            "E03_ALL_DUPLICATE_HIT",
            medium,
            tuple(
                Interval(broad_hit.start, broad_hit.end, broad_hit.strand,
                         f"EDGE_ALLDUP_{index:02d}")
                for index in range(8)
            ),
        ),
        StrainSpec(
            "E04_ALL_DUPLICATE_MISS",
            medium,
            tuple(
                Interval(broad_miss.start, broad_miss.end, broad_miss.strand,
                         f"EDGE_ALLMISS_{index:02d}")
                for index in range(8)
            ),
        ),
        StrainSpec(
            "E05_DUPLICATE_MIXED",
            medium,
            tuple(
                hit_interval(index, index % 5)
                if index % 2 == 0
                else Interval(
                    hit_interval(index, index % 5).start,
                    hit_interval(index, index % 5).end,
                    "+-"[index % 2],
                    f"EDGE_MIXED_{index:02d}",
                )
                for index in range(8)
            ),
        ),
        StrainSpec(
            "E06_NORMAL",
            medium,
            tuple(
                hit_interval(index, index) if index < 4 else miss_interval(index)
                for index in range(8)
            ),
        ),
        StrainSpec(
            "E07_MISSING_MEDIUM",
            "MISSING-MEDIUM",
            tuple(hit_interval(index, index) for index in range(8)),
        ),
    ]
    # Make the mixed strain contain four duplicated coordinates.
    mixed_base = [
        hit_interval(20 + index, index) if index < 3 else miss_interval(20 + index)
        for index in range(4)
    ]
    mixed: list[Interval] = []
    for repeat in range(2):
        for index, item in enumerate(mixed_base):
            mixed.append(
                Interval(
                    item.start,
                    item.end,
                    item.strand,
                    f"EDGE_MIXED_{repeat}_{index}",
                )
            )
    strains[5] = StrainSpec("E05_DUPLICATE_MIXED", medium, tuple(mixed))
    return target_set, strains


def serialize_reference_row(row: dict[str, object]) -> str:
    return "\t".join(
        [
            str(row["strain_id"]),
            str(row["medium"]),
            str(row["status"]),
            str(row["registered_interval_count"]),
            str(row["unique_interval_count"]),
            "true" if row["target_condition_found"] else "false",
            str(row["condition_version"]),
            str(row["target_version"]),
            str(row["intersection_cardinality"]),
            ",".join(row["candidate_target_ids"]),  # type: ignore[arg-type]
            ",".join(row["candidate_interval_ids"]),  # type: ignore[arg-type]
        ]
    )


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def write_corpus(
    tier: str,
    out_dir: Path,
    seed: int,
    order: str,
    shuffle_seed: int,
) -> dict[str, object]:
    out_dir.mkdir(parents=True, exist_ok=True)

    if tier == "edge":
        target_set, strain_list = edge_strains()
        target_sets = [target_set]
    else:
        config = TIERS[tier]
        target_sets = [
            generate_target_set(medium, count, splitmix64(seed ^ hash_medium(medium)))
            for medium, count in config.media
        ]
        strain_list = [
            generate_normal_strain(index, config.intervals_per_strain, target_sets, seed)
            for index in range(config.strain_count)
        ]

    if order == "reverse":
        strain_list = list(reversed(strain_list))
    elif order == "shuffle":
        rng = random.Random(shuffle_seed)
        rng.shuffle(strain_list)
    elif order != "forward":
        raise ValueError(f"unknown order: {order}")

    target_by_medium = {item.medium: item for item in target_sets}
    target_path = out_dir / "targets.tsv"
    strain_path = out_dir / "strains.tsv"
    interval_path = out_dir / "intervals.tsv"
    reference_path = out_dir / "reference.tsv"

    with target_path.open("w", encoding="utf-8", newline="") as handle:
        handle.write(
            "target_id\tmedium\tcondition_version\ttarget_version\tstart\tend\tstrand\n"
        )
        for target_set in target_sets:
            for target in target_set.targets:
                handle.write(
                    f"{target.target_id}\t{target_set.medium}\t"
                    f"{target_set.condition_version}\t{target_set.target_version}\t"
                    f"{target.start}\t{target.end}\t{target.strand}\n"
                )

    reference_rows: list[dict[str, object]] = []
    with strain_path.open("w", encoding="utf-8", newline="") as strain_handle, \
            interval_path.open("w", encoding="utf-8", newline="") as interval_handle, \
            reference_path.open("w", encoding="utf-8", newline="") as reference_handle:
        strain_handle.write("strain_id\tmedium\tregistered_interval_count\n")
        interval_handle.write("strain_id\tinterval_id\tstart\tend\tstrand\n")
        reference_handle.write(
            "strain_id\tmedium\tstatus\tregistered_interval_count\tunique_interval_count\t"
            "target_condition_found\tcondition_version\ttarget_version\t"
            "intersection_cardinality\tcandidate_target_ids\tcandidate_interval_ids\n"
        )
        for strain in strain_list:
            intervals = list(strain.intervals)
            if order == "reverse":
                intervals.reverse()
            elif order == "shuffle":
                id_seed = splitmix64(shuffle_seed ^ sum(ord(ch) for ch in strain.strain_id))
                random.Random(id_seed).shuffle(intervals)
            strain_handle.write(
                f"{strain.strain_id}\t{strain.medium}\t{len(intervals)}\n"
            )
            for item in intervals:
                interval_handle.write(
                    f"{strain.strain_id}\t{item.interval_id}\t{item.start}\t"
                    f"{item.end}\t{item.strand}\n"
                )
            reference_rows.append(reference_for_strain(strain, target_by_medium))

    reference_rows.sort(key=lambda row: str(row["strain_id"]))
    # reference.tsv was already streamed; rewrite it in deterministic id order so
    # forward, reverse and shuffled input orders share the same oracle file.
    with reference_path.open("w", encoding="utf-8", newline="") as handle:
        handle.write(
            "strain_id\tmedium\tstatus\tregistered_interval_count\tunique_interval_count\t"
            "target_condition_found\tcondition_version\ttarget_version\t"
            "intersection_cardinality\tcandidate_target_ids\tcandidate_interval_ids\n"
        )
        for row in reference_rows:
            handle.write(serialize_reference_row(row) + "\n")

    total_intervals = sum(len(strain.intervals) for strain in strain_list)
    manifest = {
        "schema": "strain_screen.corpus.v1",
        "tier": tier,
        "seed": seed,
        "order": order,
        "shuffle_seed": shuffle_seed,
        "strain_count": len(strain_list),
        "interval_count": total_intervals,
        "target_set_count": len(target_sets),
        "conditions": [
            {
                "medium": item.medium,
                "condition_version": item.condition_version,
                "target_version": item.target_version,
                "target_interval_count": len(item.targets),
            }
            for item in target_sets
        ],
        "files": {
            "strains": "strains.tsv",
            "intervals": "intervals.tsv",
            "targets": "targets.tsv",
            "reference": "reference.tsv",
        },
        "sha256": {
            "strains": sha256_file(strain_path),
            "intervals": sha256_file(interval_path),
            "targets": sha256_file(target_path),
            "reference": sha256_file(reference_path),
        },
    }
    (out_dir / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    return manifest


def hash_medium(medium: str) -> int:
    digest = hashlib.sha256(medium.encode("utf-8")).digest()
    return int.from_bytes(digest[:8], "little")


def main(argv: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tier", choices=["tiny", "medium", "large", "edge"], required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--seed", type=int, default=20261212)
    parser.add_argument("--order", choices=["forward", "reverse", "shuffle"], default="forward")
    parser.add_argument("--shuffle-seed", type=int, default=53)
    args = parser.parse_args(argv)

    manifest = write_corpus(
        tier=args.tier,
        out_dir=Path(args.out),
        seed=args.seed,
        order=args.order,
        shuffle_seed=args.shuffle_seed,
    )
    print(
        "GENERATED tier={tier} strains={strain_count} intervals={interval_count} "
        "target_sets={target_set_count} out={out}".format(
            tier=manifest["tier"],
            strain_count=manifest["strain_count"],
            interval_count=manifest["interval_count"],
            target_set_count=manifest["target_set_count"],
            out=args.out,
        )
    )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except BrokenPipeError:
        raise SystemExit(0)
