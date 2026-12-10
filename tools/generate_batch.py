#!/usr/bin/env python3
"""Deterministic batch generator for the reed canonical-start kernel.

Produces a batch text file in the documented reed-kernel format plus an
expected-offset JSONL computed by an independent oracle
(tools/reedoracle.py).  The generated corpus deliberately mixes the exact
boundary families from the task statement:

  * single-element sequences
  * all-equal sequences
  * exactly periodic repetitions (random motif / phase)
  * near-periodic sequences with a few mutated samples at head/tail
  * plain random integer sequences

Profiles:
  large       full-load batch (>= --target-elements, avg length >= 2048,
              length span of two orders, explicit length-64 and >=8192 groups)
  correctness small corpus with brute-force expected offsets + rotations
  ratio-short many exactly-length-64 sequences
  ratio-long  many length->=8192 sequences (default exactly 8192)
  edge        writes several tiny business-anomaly batch files into a dir

The generator is deterministic given --seed.
"""

from __future__ import annotations

import argparse
import json
import os
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from reedoracle import booth_canonical, brute_canonical, canonical  # noqa: E402


def make_values(rng: random.Random, category: str, n: int):
    """Return (values, actual_length).  Periodic categories may adjust n."""
    if category == "single":
        return [rng.randint(-999, 999)], 1

    if category == "all_equal":
        value = rng.choice([0, 1, -1, 64, 127, 255, -128,
                             rng.randint(-2000, 2000)])
        return [value] * n, n

    if category == "periodic":
        motif_len = rng.choice([1, 2, 3, 4, 7, 8, 16, 32, 64, 128, 256])
        reps = max(1, round(n / motif_len))
        actual_n = motif_len * reps
        motif = [rng.randint(-128, 127) for _ in range(motif_len)]
        values = [motif[k % motif_len] for k in range(actual_n)]
        return values, actual_n

    if category == "near_periodic":
        motif_len = rng.choice([4, 8, 16, 32, 64, 128])
        motif = [rng.randint(-128, 127) for _ in range(motif_len)]
        values = [motif[k % motif_len] for k in range(n)]
        head = min(4, n)
        tail_start = max(0, n - 4)
        mutation_count = rng.randint(1, min(6, max(1, n // 8 + 1)))
        for _ in range(mutation_count):
            if rng.random() < 0.5:
                idx = rng.randrange(head)
            else:
                idx = rng.randrange(tail_start, n)
            candidate = rng.randint(-2000, 2000)
            if candidate == values[idx]:
                candidate += 1
            values[idx] = candidate
        return values, n

    if category == "random":
        return [rng.randint(-2000, 2000) for _ in range(n)], n

    raise ValueError(f"unknown category {category}")


class BatchWriter:
    def __init__(self, batch_path: Path, expected_path: Path,
                 sample_rate: float, target_frequency: float,
                 write_header: bool = True, header_extra: str = ""):
        self.batch_path = batch_path
        self.expected_path = expected_path
        self.batch_f = batch_path.open("w", encoding="utf-8", newline="\n")
        self.expected_f = expected_path.open("w", encoding="utf-8", newline="\n")
        self.count = 0
        self.elements = 0
        self.lengths: list[int] = []
        self.categories: dict[str, int] = {}
        if write_header:
            header = (f"# batch sample_rate={_fmt_num(sample_rate)} "
                      f"target_frequency={_fmt_num(target_frequency)}")
            if header_extra:
                header += " " + header_extra
            self.batch_f.write(header + "\n")

    def add(self, seq_id: str, values: list[int], category: str,
            expected_offset: int | None = None) -> int:
        if expected_offset is None:
            expected_offset = canonical(values)
        line = seq_id + " " + " ".join(str(v) for v in values) + "\n"
        self.batch_f.write(line)
        record = {
            "id": seq_id,
            "offset": expected_offset,
            "length": len(values),
            "category": category,
        }
        self.expected_f.write(json.dumps(record, ensure_ascii=False) + "\n")
        self.count += 1
        self.elements += len(values)
        self.lengths.append(len(values))
        self.categories[category] = self.categories.get(category, 0) + 1
        return expected_offset

    def close(self) -> dict:
        self.batch_f.close()
        self.expected_f.close()
        lengths = self.lengths
        manifest = {
            "batch": str(self.batch_path),
            "expected": str(self.expected_path),
            "sequence_count": self.count,
            "processed_elements": self.elements,
            "average_length": (self.elements / self.count) if self.count else 0.0,
            "min_length": min(lengths) if lengths else 0,
            "max_length": max(lengths) if lengths else 0,
            "categories": self.categories,
            "length_eq_64": sum(1 for n in lengths if n == 64),
            "length_ge_8192": sum(1 for n in lengths if n >= 8192),
        }
        return manifest


def _fmt_num(value: float) -> str:
    if float(int(value)) == value:
        return str(int(value))
    return repr(value)


def fit_length(values: list[int], length: int) -> list[int]:
    """Repeat/truncate a sequence cyclically to exactly ``length``."""
    if len(values) == length:
        return values
    if not values:
        return [0] * length
    repeated = (values * ((length // len(values)) + 1))[:length]
    return repeated


def _check_oracle_consistency(rng: random.Random, samples: int = 40) -> None:
    """Cross-check the linear Booth oracle against brute force on medium seqs."""
    for _ in range(samples):
        n = rng.randint(1, 220)
        alphabet = rng.randint(1, 6)
        seq = [rng.randrange(alphabet) - 1 for _ in range(n)]
        assert booth_canonical(seq) == brute_canonical(seq), (n, seq)


def generate_large(args: argparse.Namespace) -> dict:
    rng = random.Random(args.seed)
    _check_oracle_consistency(rng)
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    batch_path = out_dir / "batch_large.batch"
    expected_path = out_dir / "batch_large.expected.jsonl"
    writer = BatchWriter(batch_path, expected_path, args.sample_rate,
                         args.target_frequency)

    seq_index = 0

    def next_id(prefix: str) -> str:
        nonlocal seq_index
        seq_index += 1
        return f"{prefix}-{seq_index:07d}"

    # Hand-planted boundary families.
    writer.add(next_id("edge-single"), [rng.randint(-999, 999)], "single", 0)
    for n in (64, 10000):
        writer.add(next_id("edge-alleq"), [rng.choice([0, 1, 127, 255])] * n,
                   "all_equal", 0)
    fixed_periodic = [
        (64, 64), (128, 16), (1024, 64), (8192, 64), (8192, 128),
        (16384, 128), (12000, 256), (2048, 32),
    ]
    for n, p in fixed_periodic:
        motif = [rng.randint(-128, 127) for _ in range(p)]
        values = [motif[k % p] for k in range(n)]
        writer.add(next_id("edge-periodic"), values, "periodic")
    for n in (64, 256, 4096, 8192, 9000, 16384):
        values, actual = make_values(rng, "near_periodic", n)
        writer.add(next_id("edge-near"), values, "near_periodic")

    # Dedicated exactly-64 group (feeds the short timing bucket).
    short_categories = ["random", "periodic", "near_periodic", "all_equal"]
    for _ in range(args.short64_count):
        category = rng.choice(short_categories)
        if category == "all_equal":
            values, n = make_values(rng, category, 64)
        elif category == "periodic":
            values, n = make_values(rng, category, 64)
            values = fit_length(values, 64)
        else:
            values, n = make_values(rng, category, 64)
        values = fit_length(values, 64)
        writer.add(next_id("g64"), values, category)

    # Dedicated long group (feeds the >=8192 timing bucket).
    for _ in range(args.long_count):
        n = rng.choice([8192, 8192, 8192, 10000, 12000, 16384, 20000])
        category = rng.choices(
            ["periodic", "near_periodic", "random", "all_equal"],
            weights=[40, 35, 20, 5])[0]
        values, actual = make_values(rng, category, n)
        writer.add(next_id("glong"), values, category)

    # Bulk population with a log-spaced length mixture whose mean is well
    # above 2048 and whose span covers roughly two orders of magnitude.
    bands = [
        (48, 128, 8),
        (128, 512, 12),
        (512, 2048, 25),
        (2048, 6144, 35),
        (6144, 12288, 20),
    ]
    band_choices: list[tuple[int, int]] = []
    for lo, hi, weight in bands:
        band_choices.extend([(lo, hi)] * weight)
    category_weights = [
        ("periodic", 34),
        ("near_periodic", 30),
        ("random", 26),
        ("all_equal", 6),
        ("single", 4),  # singles only land at tiny lengths below
    ]
    cat_choices: list[str] = []
    for category, weight in category_weights:
        cat_choices.extend([category] * weight)

    while writer.elements < args.target_elements:
        category = rng.choice(cat_choices)
        if category == "single":
            values, n = make_values(rng, "single", 1)
        elif category == "all_equal":
            lo, hi = rng.choice(band_choices)
            n = rng.randint(max(64, lo), hi)
            values, n = make_values(rng, "all_equal", n)
        else:
            lo, hi = rng.choice(band_choices)
            if category == "periodic":
                # Periodic generator snaps to an exact multiple of a motif;
                # pick a target inside the band and let it adjust.
                n = rng.randint(lo, hi)
            else:
                n = rng.randint(lo, hi)
            values, n = make_values(rng, category, n)
        writer.add(next_id("bulk"), values, category)

    manifest = writer.close()
    manifest["profile"] = "large"
    manifest["seed"] = args.seed
    manifest["sample_rate"] = args.sample_rate
    manifest["target_frequency"] = args.target_frequency
    (out_dir / "batch_large.manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8")
    return manifest


def generate_correctness(args: argparse.Namespace) -> dict:
    rng = random.Random(args.seed)
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    batch_path = out_dir / "corpus_correctness.batch"
    expected_path = out_dir / "corpus_correctness.expected.jsonl"
    writer = BatchWriter(batch_path, expected_path, 48000.0, 440.0)
    index = 0

    def add_seq(values: list[int], category: str,
                expected: int | None = None) -> None:
        nonlocal index
        index += 1
        writer.add(f"c{index:05d}", values, category,
                   expected if expected is not None else brute_canonical(values))

    # Exhaustive-ish tiny alphabet sequences up to length 10.
    for n in range(1, 11):
        for mask in range(1 << n):
            seq = [(mask >> k) & 1 for k in range(n)]
            add_seq(seq, "exhaustive-binary")
    for n in range(1, 8):
        for mask in range(3 ** n):
            value = mask
            seq = []
            for _ in range(n):
                seq.append(value % 3 - 1)
                value //= 3
            add_seq(seq, "exhaustive-ternary")

    # Random medium sequences plus explicit rotations of each.
    for _ in range(args.correctness_random):
        n = rng.randint(1, 220)
        alphabet = rng.randint(1, 6)
        seq = [rng.randrange(alphabet) - 1 for _ in range(n)]
        add_seq(seq, "random-small")
        shift = rng.randrange(n)
        rotated = seq[shift:] + seq[:shift]
        add_seq(rotated, "rotated")
        # The rotated entry's answer must point at the same canonical element.

    # Tricky named families with hand checks.
    named = [
        ([7], "single"),
        ([3, 3, 3, 3, 3], "all_equal"),
        ([0, 1, 0, 1, 0, 1, 0, 1], "periodic"),
        ([1, 0, 1, 0, 1, 0, 1, 0], "periodic-rot"),
        ([3, 1, 4, 3, 1, 4, 3, 1, 4], "periodic"),
        ([0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 9], "near_periodic"),
        ([-1, -5, -1, -5, -1, -5], "periodic"),
    ]
    for values, category in named:
        add_seq(values, category)

    manifest = writer.close()
    manifest["profile"] = "correctness"
    manifest["seed"] = args.seed
    (out_dir / "corpus_correctness.manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8")
    return manifest


def generate_ratio(args: argparse.Namespace, kind: str) -> dict:
    rng = random.Random(args.seed if kind == "short" else args.seed + 1)
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    if kind == "short":
        batch_path = out_dir / "ratio_short64.batch"
        expected_path = out_dir / "ratio_short64.expected.jsonl"
        writer = BatchWriter(batch_path, expected_path, 48000.0, 440.0)
        for i in range(args.ratio_count):
            category = rng.choice(["random", "periodic", "near_periodic",
                                   "all_equal"])
            if category == "all_equal":
                values, _ = make_values(rng, "all_equal", 64)
            else:
                values, _ = make_values(rng, category, 64)
                values = fit_length(values, 64)
            writer.add(f"rs-{i:06d}", values, category)
    else:
        batch_path = out_dir / "ratio_long8192.batch"
        expected_path = out_dir / "ratio_long8192.expected.jsonl"
        writer = BatchWriter(batch_path, expected_path, 48000.0, 440.0)
        for i in range(args.ratio_count):
            n = args.long_length
            category = rng.choices(
                ["periodic", "near_periodic", "random", "all_equal"],
                weights=[40, 35, 20, 5])[0]
            if category == "periodic" and n == 8192:
                # Keep the group length exactly 8192 with a power-of-two motif.
                motif_len = rng.choice([1, 2, 4, 8, 16, 32, 64, 128, 256])
                motif = [rng.randint(-128, 127) for _ in range(motif_len)]
                values = [motif[k % motif_len] for k in range(n)]
            else:
                values, _ = make_values(rng, category, n)
            writer.add(f"rl-{i:06d}", values, category)
    manifest = writer.close()
    manifest["profile"] = f"ratio-{kind}"
    manifest["seed"] = args.seed
    return manifest


def generate_edge(args: argparse.Namespace) -> dict:
    out_dir = Path(args.out_dir) / "edge"
    out_dir.mkdir(parents=True, exist_ok=True)
    files = {
        "ok_mixed.batch": (
            "# batch sample_rate=48000 target_frequency=440\n"
            "edge-single 7\n"
            "edge-all 5 5 5\n"
            "edge-per 0 1 0 1\n"
        ),
        "bad_description.batch": (
            "# batch sample_rate=0 target_frequency=not-a-number\n"
            "seq-a 4 4 1 4\n"
            "seq-b 1 2 3 1 2 3\n"
        ),
        "missing_description.batch": (
            "only-seq 9 8 7\n"
        ),
        "empty_sequences.batch": (
            "# batch sample_rate=44100 target_frequency=330\n"
            "before 1 0 1\n"
            "empty-one\n"
            "empty-two\n"
            "after 2 2 1 2 2\n"
        ),
        "empty_batch.batch": (
            "# just a comment\n\n   \n"
        ),
        "empty_batch_bad_desc.batch": (
            "# batch sample_rate=-1 target_frequency=1e9\n"
        ),
    }
    for name, content in files.items():
        (out_dir / name).write_text(content, encoding="utf-8")
    return {"profile": "edge", "dir": str(out_dir), "files": list(files)}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile",
                        choices=["large", "correctness", "ratio-short",
                                 "ratio-long", "edge"])
    parser.add_argument("--out-dir", default="work/dataset")
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--target-elements", type=int, default=40_000_000)
    parser.add_argument("--short64-count", type=int, default=300)
    parser.add_argument("--long-count", type=int, default=1200)
    parser.add_argument("--ratio-count", type=int, default=2000)
    parser.add_argument("--long-length", type=int, default=8192)
    parser.add_argument("--correctness-random", type=int, default=1500)
    parser.add_argument("--sample-rate", type=float, default=48000.0)
    parser.add_argument("--target-frequency", type=float, default=440.0)
    args = parser.parse_args(argv)

    if args.profile == "large":
        manifest = generate_large(args)
    elif args.profile == "correctness":
        manifest = generate_correctness(args)
    elif args.profile == "ratio-short":
        manifest = generate_ratio(args, "short")
    elif args.profile == "ratio-long":
        manifest = generate_ratio(args, "long")
    else:
        manifest = generate_edge(args)

    print(json.dumps(manifest, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
