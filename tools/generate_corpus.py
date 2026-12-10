#!/usr/bin/env python3
"""Deterministic pigment-lab corpus generator.

Generates a batch-organized corpus that exercises every irregularity described
in the task: zero/tiny/scale-multiplied weights, support-0/support-1
categories, exact 0/1 probabilities, constant-probability batches, duplicate
rows, cross-batch repeated sample ids and a controlled quality trajectory for
batches 200..300.

Only the Python standard library is used.
"""

from __future__ import annotations

import argparse
import json
import math
import random
from pathlib import Path

PIGMENT_NAMES = [
    "赭石", "朱砂", "石青", "石绿", "铅白", "炭黑",
    "藤黄", "胭脂", "赭黄", "花青", "蛤粉", "金箔",
]

SCENARIO_NORMAL = "normal"
SCENARIO_SPARSE_ZERO = "sparse_zero_category"
SCENARIO_SPARSE_ONE = "sparse_one_category"
SCENARIO_SPARSE_BOTH = "sparse_zero_and_one"
SCENARIO_CONSTANT = "constant_probability"
SCENARIO_TINY_WEIGHT = "tiny_weight_sum"
SCENARIO_ZERO_WEIGHT = "all_zero_weights"


def triangle_alpha(batch_number: int) -> float:
    """Deterministic zig-zag skill trajectory for batches 200..300."""
    t = batch_number - 200
    phase = t % 16
    tri = 2.0 * abs(phase / 8.0 - 1.0) - 1.0  # 1 -> -1 -> 1
    return 0.5 + 0.28 * tri


def balanced_labels(rng: random.Random, k: int, n: int,
                    excluded: tuple[int, ...] = ()) -> list[int]:
    choices = [c for c in range(k) if c not in excluded]
    labels = [choices[j % len(choices)] for j in range(n)]
    rng.shuffle(labels)
    return labels


def mixture_probs(k: int, label: int, alpha: float) -> list[float]:
    u = 1.0 / k
    probs = [u * (1.0 - alpha) for _ in range(k)]
    probs[label] += alpha
    return probs


def rich_probs(rng: random.Random, k: int, label: int, skill: float) -> list[float]:
    logits = []
    boost = 1.5 + 3.5 * skill
    for c in range(k):
        if c == label:
            logits.append(boost + rng.gauss(0.0, 0.22))
        else:
            logits.append(rng.gauss(0.0, 0.85) - 0.55)
    m = max(logits)
    exps = [math.exp(x - m) for x in logits]
    total = sum(exps)
    return [x / total for x in exps]


def constant_vector(rng: random.Random, k: int) -> list[float]:
    pattern = rng.randrange(4)
    if pattern == 0:
        return [1.0 / k for _ in range(k)]
    if pattern == 1:
        v = [rng.random() + 0.2 for _ in range(k)]
        total = sum(v)
        return [x / total for x in v]
    if pattern == 2:
        # Contains exact zeros.
        zeros = set(rng.sample(range(k), rng.randint(1, max(1, k - 2))))
        v = [0.0 if c in zeros else rng.random() + 0.15 for c in range(k)]
        total = sum(v)
        return [x / total for x in v]
    # One dominant coordinate (still a valid vector, no exact extreme).
    dominant = rng.randrange(k)
    v = [rng.random() * 0.25 + 0.05 for _ in range(k)]
    v[dominant] = rng.uniform(0.55, 0.9)
    total = sum(v)
    return [x / total for x in v]


def extreme_row(rng: random.Random, k: int, label: int,
                sample_id: str, weight: float) -> dict:
    mode = rng.randrange(3)
    probs = [0.0] * k
    if mode == 0:  # perfect prediction: exact 1 at true class
        probs[label] = 1.0
    elif mode == 1:  # confident wrong: exact 1 at a wrong class
        wrong = (label + 1 + rng.randrange(max(1, k - 1))) % k
        probs[wrong] = 1.0
    else:  # exact zero mass moved onto the true class
        z = (label + 1 + rng.randrange(max(1, k - 1))) % k
        base = mixture_probs(k, label, rng.uniform(0.55, 0.9))
        moved = base[z]
        base[z] = 0.0
        base[label] = min(1.0, base[label] + moved)
        probs = base
    return {"sample_id": sample_id, "probabilities": probs,
            "label": label, "weight": weight}


def build_special_schedule(batches: int) -> dict[int, str]:
    def frac(f: float) -> int:
        return min(batches - 1, int(round(f * (batches - 1))))

    special: dict[int, str] = {}

    def claim(indices, scenario):
        for idx in indices:
            if 0 <= idx < batches and idx not in special:
                special[idx] = scenario

    # Kept outside batches 200..300 so the mandated 100-pair direction window
    # only contains score-bearing batches (the undeterminable class is still
    # exercised elsewhere in the corpus).
    claim([frac(0.10), frac(0.62)], SCENARIO_ZERO_WEIGHT)
    claim([frac(f) for f in (0.05, 0.20, 0.37, 0.55, 0.72, 0.95)],
          SCENARIO_TINY_WEIGHT)
    claim([frac(f) for f in (0.08, 0.18, 0.30, 0.42, 0.50, 0.63, 0.78, 0.88)],
          SCENARIO_CONSTANT)
    return special


def choose_base_count(rng: random.Random, max_records: int) -> int:
    roll = rng.random()
    if roll < 0.12:
        n = 4000
    elif roll < 0.30:
        n = rng.randint(2000, 3999)
    elif roll < 0.60:
        n = rng.randint(500, 1999)
    else:
        n = rng.randint(20, 499)
    return max(20, min(n, max_records, 3990))


def generate_batch(i: int, batches: int, seed: int, max_records: int,
                   pool_ids: list[str]) -> dict:
    rng = random.Random(seed * 1_000_003 + i * 97 + 17)
    batch_number = i + 1
    k = 6 + rng.randrange(7)
    categories = PIGMENT_NAMES[:k]
    special = build_special_schedule(batches)
    scenario = special.get(i)
    if scenario is None:
        scenario = [SCENARIO_NORMAL, SCENARIO_SPARSE_ZERO,
                    SCENARIO_SPARSE_ONE, SCENARIO_SPARSE_BOTH][i % 4]

    n = choose_base_count(rng, max_records)
    if scenario == SCENARIO_NORMAL:
        n = max(n, min(3 * k + 2, max_records))
    n = max(20, min(n, max_records, 3990))

    # Labels with the requested support pathology.
    if scenario == SCENARIO_SPARSE_ZERO:
        zero_cat = i % k
        labels = balanced_labels(rng, k, n, excluded=(zero_cat,))
    elif scenario == SCENARIO_SPARSE_ONE:
        one_cat = (i * 3 + 1) % k
        other = [c for c in range(k) if c != one_cat]
        labels = [one_cat] + [other[j % len(other)] for j in range(n - 1)]
        rng.shuffle(labels)
        # Re-force exactly one occurrence after shuffle.
        labels[0] = one_cat
        for j in range(1, n):
            labels[j] = other[(j - 1) % len(other)]
    elif scenario == SCENARIO_SPARSE_BOTH:
        zero_cat = i % k
        one_cat = (i + 1) % k
        if one_cat == zero_cat:
            one_cat = (one_cat + 1) % k
        core = [c for c in range(k) if c not in (zero_cat, one_cat)]
        labels = [one_cat] + [core[j % len(core)] for j in range(n - 1)]
        rng.shuffle(labels)
        labels[0] = one_cat
        for j in range(1, n):
            labels[j] = core[(j - 1) % len(core)]
    else:
        labels = balanced_labels(rng, k, n)

    support = [0] * k
    for y in labels:
        support[y] += 1

    # Whole-batch weight multiplier (the data itself contains scaled batches).
    if scenario == SCENARIO_TINY_WEIGHT:
        batch_const = 1e-10
    elif scenario == SCENARIO_ZERO_WEIGHT:
        batch_const = 1.0
    else:
        batch_const = [1.0, 1.0, 1.0, 1e3, 1e-2, 2.5, 0.5, 10.0][i % 8]

    trajectory = 200 <= batch_number <= 300
    alpha_t = triangle_alpha(batch_number) if trajectory else None
    skill = rng.uniform(0.25, 0.9)

    constant_vec = constant_vector(rng, k) if scenario == SCENARIO_CONSTANT else None

    # Pool ids are sampled without replacement inside a batch so that every
    # base row has a unique id; the same pool is reused across batches, which
    # creates the cross-batch repeated sample ids. Explicit duplicate copies
    # below are the only within-batch repeated entries.
    pool_shuffled = list(pool_ids)
    rng.shuffle(pool_shuffled)
    pool_cursor = 0

    records: list[dict] = []
    for j in range(n):
        label = labels[j]
        if rng.random() < 0.62:
            sample_id = pool_shuffled[pool_cursor % len(pool_shuffled)]
            pool_cursor += 1
        else:
            sample_id = f"B{batch_number:04d}-R{j:05d}"

        if scenario == SCENARIO_ZERO_WEIGHT:
            weight = 0.0
        elif scenario == SCENARIO_TINY_WEIGHT:
            weight = rng.uniform(0.5, 2.0) * batch_const
        else:
            if rng.random() < 0.18:
                base_w = 10 ** rng.uniform(-5.0, -2.0)
            else:
                base_w = 10 ** rng.uniform(math.log10(0.2), math.log10(8.0))
            weight = base_w * batch_const

        if constant_vec is not None:
            probs = list(constant_vec)
        elif trajectory:
            probs = mixture_probs(k, label, alpha_t)
        else:
            probs = rich_probs(rng, k, label, skill)

        records.append({"sample_id": sample_id, "probabilities": probs,
                        "label": label, "weight": weight})

    # Inject exact 0/1 extreme records (at least one per non-constant batch).
    extreme_count = 0
    if scenario != SCENARIO_CONSTANT:
        wanted = 1 if trajectory else rng.randint(1, 4)
        for e in range(wanted):
            if len(records) >= 4000:
                break
            label = rng.randrange(k)
            sid = f"B{batch_number:04d}-EXT{e:02d}"
            if scenario == SCENARIO_ZERO_WEIGHT:
                w = 0.0
            else:
                w = rng.uniform(0.5, 3.0) * (batch_const if batch_const > 0 else 1.0)
            records.append(extreme_row(rng, k, label, sid, w))
            extreme_count += 1

    # Inject zero-weight samples on records whose category has ample support,
    # so a support>=2 category never loses all of its weight.
    zero_injected = 0
    if scenario not in (SCENARIO_ZERO_WEIGHT, SCENARIO_TINY_WEIGHT) and rng.random() < 0.65:
        candidates = [idx for idx, rec in enumerate(records)
                      if support[rec["label"]] >= 6]
        rng.shuffle(candidates)
        zc = min(rng.randint(1, 3), len(candidates))
        for idx in candidates[:zc]:
            records[idx]["weight"] = 0.0
            zero_injected += 1

    # Inject exact in-batch duplicate rows (same sample id and full payload).
    dup_count = 0
    if rng.random() < 0.9:
        dup_wanted = rng.randint(1, 5)
        for _ in range(dup_wanted):
            if len(records) >= 4000:
                break
            source = records[rng.randrange(min(n, len(records)))]
            records.append(dict(source))
            dup_count += 1

    return {
        "schema": "pigment-batch/1",
        "batch_id": f"B{batch_number:04d}",
        "order": batch_number,
        "categories": categories,
        "category_count": k,
        "scenario": scenario,
        "weight_constant": batch_const,
        "trajectory_alpha": alpha_t,
        "extreme_records_injected": extreme_count,
        "zero_weight_records_injected": zero_injected,
        "duplicate_rows_injected": dup_count,
        "records": records,
    }


def build_manual_reviews(batches: list[dict]) -> dict:
    reviews = []
    for batch in batches:
        bid = batch["batch_id"]
        scenario = batch["scenario"]
        support = [0] * batch["category_count"]
        weight_sum = 0.0
        for rec in batch["records"]:
            support[rec["label"]] += 1
            if rec["weight"] > 0:
                weight_sum += rec["weight"]
        if scenario == SCENARIO_ZERO_WEIGHT or weight_sum <= 0:
            expected_status = "undeterminable"
            categories = []
        elif scenario == SCENARIO_CONSTANT or any(s < 2 for s in support) or \
                weight_sum < 1e-6:
            expected_status = "review"
            categories = [
                {"category_index": c,
                 "category": batch["categories"][c],
                 "support_count": support[c],
                 "expected_evaluable": support[c] >= 2,
                 "reason": (None if support[c] >= 2
                            else ("support_zero" if support[c] == 0 else "support_one"))}
                for c in range(batch["category_count"])
            ]
        else:
            expected_status = "usable"
            categories = [
                {"category_index": c,
                 "category": batch["categories"][c],
                 "support_count": support[c],
                 "expected_evaluable": True}
                for c in range(batch["category_count"])
            ]
        reviews.append({
            "batch_id": bid,
            "order": batch["order"],
            "reviewer": "修复研究员（手工复核）",
            "review_scope": "full_corpus_audit",
            "expected_status": expected_status,
            "categories": categories,
            "note": "稀疏类别按支持样本数 0/1 判定不可评估；权重总和非正批次不可判。",
        })
    return {"schema": "pigment-manual-reviews/1", "reviews": reviews}


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate the pigment-lab corpus")
    parser.add_argument("--out", required=True, type=Path,
                        help="Output directory (batches/ is created inside)")
    parser.add_argument("--batches", type=int, default=300)
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--max-records", type=int, default=4000,
                        help="Cap on records per batch")
    args = parser.parse_args()

    if not (1 <= args.batches <= 2000):
        raise SystemExit("--batches must be in [1, 2000]")
    if args.max_records < 20:
        raise SystemExit("--max-records must be >= 20")

    batches_dir = args.out / "batches"
    batches_dir.mkdir(parents=True, exist_ok=True)

    pool_ids = [f"PIG-S-{k:06d}" for k in range(4000)]
    batches = []
    for i in range(args.batches):
        batch = generate_batch(i, args.batches, args.seed, args.max_records, pool_ids)
        path = batches_dir / f"batch-{i + 1:04d}.json"
        with path.open("w", encoding="utf-8") as f:
            json.dump(batch, f, ensure_ascii=False, separators=(",", ":"))
        batches.append(batch)

    manifest = {
        "schema": "pigment-manifest/1",
        "seed": args.seed,
        "batch_count": args.batches,
        "max_records": args.max_records,
        "category_name_pool": PIGMENT_NAMES,
        "files": [f"batches/batch-{i + 1:04d}.json" for i in range(args.batches)],
        "scenarios": {b["batch_id"]: b["scenario"] for b in batches},
        "trajectory_batches": [b["batch_id"] for b in batches
                              if b["order"] >= 200 and b["order"] <= 300],
    }
    with (args.out / "manifest.json").open("w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)

    reviews = build_manual_reviews(batches)
    with (args.out / "manual_reviews.json").open("w", encoding="utf-8") as f:
        json.dump(reviews, f, ensure_ascii=False, indent=2)

    total_records = sum(len(b["records"]) for b in batches)
    scenario_counts: dict[str, int] = {}
    for b in batches:
        scenario_counts[b["scenario"]] = scenario_counts.get(b["scenario"], 0) + 1
    print(f"generated {args.batches} batches, {total_records} records under {args.out}")
    print("scenarios:", json.dumps(scenario_counts, ensure_ascii=False, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
