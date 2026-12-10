#!/usr/bin/env python3
"""Independent reference scorer for the pigment-lab corpus.

Laboratory independent calculation basis. It is a separate, straightforward
Python implementation (standard library only) of the same statistical
definition documented in README.md; it never imports or calls the C++ kernel.
A single deterministic pass per batch accumulates the weighted moments; final
normalizations use the accumulated sums. Outputs reference.json.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
from typing import Any

TINY_WEIGHT_SUM = 1e-6
Z = 1.959963984540054


def load_batch_files(input_path: Path) -> list[Path]:
    if input_path.is_file():
        return [input_path]
    batches_dir = input_path / "batches"
    if batches_dir.is_dir():
        files = sorted(batches_dir.glob("batch-*.json"))
        if files:
            return files
        files = sorted(batches_dir.glob("*.json"))
        if files:
            return files
    files = sorted(input_path.glob("batch-*.json"))
    if files:
        return files
    return sorted(p for p in input_path.glob("*.json")
                  if p.name not in {"reference.json", "manual_reviews.json",
                                    "manifest.json", "result.json"})


def load_batch(path: Path) -> dict[str, Any]:
    data = json.loads(path.read_text(encoding="utf-8"))
    if isinstance(data, dict) and isinstance(data.get("records"), list):
        return data
    if isinstance(data, dict) and isinstance(data.get("batches"), list):
        return data["batches"][0]
    raise ValueError(f"unrecognized batch file: {path}")


def clamp(x: float, lo: float, hi: float) -> float:
    return max(lo, min(hi, x))


def compute_batch(batch: dict[str, Any], seen_ids: set[str]) -> dict[str, Any]:
    bid = str(batch.get("batch_id") or batch.get("id") or "batch")
    order = int(batch.get("order") or batch.get("index") or 0)
    categories = list(batch.get("categories") or batch.get("classes") or [])
    raw_records = list(batch.get("records") or batch.get("samples") or [])
    k = len(categories) or max(
        len(r.get("probabilities") or r.get("probs") or []) for r in raw_records)
    if not categories:
        categories = [f"class_{c}" for c in range(k)]

    rows: list[dict[str, Any]] = []
    support = [0] * k
    id_counts: dict[str, int] = {}
    signatures: set[tuple] = set()
    extreme_records = 0
    constant = bool(raw_records)
    first_p: list[float] | None = None
    finite_input = True

    for idx, rec in enumerate(raw_records):
        probs = [float(x) for x in (rec.get("probabilities") or rec.get("probs")
                                    or rec.get("p") or [])]
        label_value = rec.get("label", rec.get("true_label", rec.get("y", -1)))
        if isinstance(label_value, str):
            label = categories.index(label_value) if label_value in categories else -1
            if label < 0:
                try:
                    label = int(label_value)
                except ValueError:
                    label = -1
        else:
            label = int(label_value)
        weight = float(rec.get("weight", rec.get("sample_weight", 1.0)))
        sample_id = str(rec.get("sample_id") or rec.get("id") or f"__row_{idx}")
        rows.append({"id": sample_id, "p": probs, "y": label, "w": weight})

        if 0 <= label < k:
            support[label] += 1
        id_counts[sample_id] = id_counts.get(sample_id, 0) + 1
        signatures.add((sample_id, label, weight, tuple(probs)))
        if any(p == 0.0 or p == 1.0 for p in probs):
            extreme_records += 1
        if not (math.isfinite(weight) and all(math.isfinite(p) for p in probs)):
            finite_input = False
        if first_p is None:
            first_p = probs
        elif probs != first_p:
            constant = False

    unique_count = len(id_counts)
    duplicate_extra = len(rows) - unique_count
    exact_extra = len(rows) - len(signatures)

    cross_records = 0
    cross_unique: set[str] = set()
    for row in rows:
        if not row["id"].startswith("__row_") and row["id"] in seen_ids:
            cross_records += 1
            cross_unique.add(row["id"])
    for sid in id_counts:
        if not sid.startswith("__row_"):
            seen_ids.add(sid)

    positive = [r for r in rows if math.isfinite(r["w"]) and r["w"] > 0.0]
    w_sum = math.fsum(r["w"] for r in positive) if positive else 0.0
    w2_sum = math.fsum(r["w"] * r["w"] for r in positive) if positive else 0.0
    batch_evaluable = finite_input and math.isfinite(w_sum) and w_sum > 0.0

    result: dict[str, Any] = {
        "batch_id": bid, "order": order, "category_count": k,
        "record_count": len(rows),
        "effective_sample_count": unique_count,
        "duplicate_entry_count": duplicate_extra,
        "exact_duplicate_entry_count": exact_extra,
        "cross_batch_repeated_record_count": cross_records,
        "cross_batch_repeated_unique_id_count": len(cross_unique),
        "support_counts": support,
        "extreme_probability_records": extreme_records,
        "probability_constant": constant,
        "weight_sum": w_sum if batch_evaluable else None,
        "weight_sum_finite": math.isfinite(w_sum),
        "batch_evaluable": batch_evaluable,
        "categories": [], "merges": [],
    }

    if not batch_evaluable:
        result["status"] = "undeterminable"
        result["brier_score"] = None
        result["quality_score"] = None
        reason = "nonfinite_weight_sum" if not math.isfinite(w_sum) else "zero_weight_sum"
        for c in range(k):
            result["categories"].append({
                "category_index": c, "category": categories[c],
                "support_count": support[c], "evaluable": False, "reason": reason,
                "brier": None, "calibration_bias": None,
                "interval_low": None, "interval_high": None,
                "class_weight": None, "class_conditional_score": None,
            })
        return result

    cat_sq = [0.0] * k
    cat_bias = [0.0] * k
    class_cond_num = [0.0] * k
    class_w = [0.0] * k
    cross_acc = [[0.0] * k for _ in range(k)]
    pair_cond = [[0.0] * k for _ in range(k)]
    global_brier = 0.0

    for row in positive:
        probs, y, w = row["p"], row["y"], row["w"]
        if len(probs) != k or not (0 <= y < k):
            continue
        residual = [probs[c] - (1.0 if c == y else 0.0) for c in range(k)]
        record_brier = 0.0
        for c in range(k):
            sq = residual[c] * residual[c]
            record_brier += sq
            cat_sq[c] += w * sq
            cat_bias[c] += w * residual[c]
            if c == y:
                miss = 1.0 - probs[c]
                class_cond_num[c] += w * miss * miss
                class_w[c] += w
        global_brier += w * record_brier
        for a in range(k):
            ra = residual[a]
            for b in range(a + 1, k):
                cross_acc[a][b] += w * ra * residual[b]
                if y == a or y == b:
                    q = probs[a] + probs[b]
                    miss = 1.0 - q
                    pair_cond[a][b] += w * miss * miss

    brier_score = clamp(global_brier / w_sum, 0.0, 2.0)
    quality_score = clamp(1.0 - brier_score / 2.0, 0.0, 1.0)
    result["brier_score"] = brier_score
    result["quality_score"] = quality_score

    has_zero_class_weight = False
    for c in range(k):
        brier_c = cat_sq[c] / w_sum
        bias_c = cat_bias[c] / w_sum
        variance = max(0.0, brier_c - bias_c * bias_c)
        n_eff = max(1.0, (w_sum * w_sum / w2_sum) if w2_sum > 0 else 1.0)
        se = math.sqrt(variance / n_eff)
        low = clamp(bias_c - Z * se, -1.0, 1.0)
        high = clamp(bias_c + Z * se, -1.0, 1.0)
        class_score = (clamp(1.0 - class_cond_num[c] / class_w[c], 0.0, 1.0)
                       if class_w[c] > 0 else None)

        if support[c] == 0:
            evaluable, reason = False, "support_zero"
        elif support[c] == 1:
            evaluable, reason = False, "support_one"
        elif class_w[c] <= 0:
            evaluable, reason = False, "zero_class_weight"
            has_zero_class_weight = True
        else:
            evaluable, reason = True, None

        result["categories"].append({
            "category_index": c, "category": categories[c],
            "support_count": support[c], "evaluable": evaluable, "reason": reason,
            "brier": brier_c if evaluable else None,
            "calibration_bias": bias_c if evaluable else None,
            "interval_low": low if evaluable else None,
            "interval_high": high if evaluable else None,
            "class_weight": class_w[c],
            "class_conditional_score": class_score,
        })

    has_sparse = any(s < 2 for s in support) or has_zero_class_weight or \
        any(class_w[c] <= 0 for c in range(k))
    tiny = w_sum < TINY_WEIGHT_SUM

    for a in range(k):
        for b in range(a + 1, k):
            merged_component = cat_sq[a] + cat_sq[b] + 2.0 * cross_acc[a][b]
            merged_brier = clamp(
                (global_brier - cat_sq[a] - cat_sq[b] + merged_component) / w_sum,
                0.0, 2.0)
            merged_quality = clamp(1.0 - merged_brier / 2.0, 0.0, 1.0)

            pair_w = class_w[a] + class_w[b]
            score_a = (clamp(1.0 - class_cond_num[a] / class_w[a], 0.0, 1.0)
                       if class_w[a] > 0 else None)
            score_b = (clamp(1.0 - class_cond_num[b] / class_w[b], 0.0, 1.0)
                       if class_w[b] > 0 else None)
            weighted_num = 0.0
            weighted_den = 0.0
            if class_w[a] > 0 and score_a is not None:
                weighted_num += class_w[a] * score_a
                weighted_den += class_w[a]
            if class_w[b] > 0 and score_b is not None:
                weighted_num += class_w[b] * score_b
                weighted_den += class_w[b]

            bound_available = pair_w > 0 and weighted_den > 0
            if bound_available:
                merged_pair_quality = clamp(1.0 - pair_cond[a][b] / pair_w, 0.0, 1.0)
                bound_low = weighted_num / weighted_den
                within = (merged_pair_quality >= bound_low - 1e-10
                          and merged_pair_quality <= 1.0 + 1e-10)
            else:
                merged_pair_quality = None
                bound_low = None
                within = True

            result["merges"].append({
                "a": a, "b": b,
                "a_name": categories[a], "b_name": categories[b],
                "support_a": support[a], "support_b": support[b],
                "class_weight_a": class_w[a], "class_weight_b": class_w[b],
                "pair_score_a": score_a if bound_available else None,
                "pair_score_b": score_b if bound_available else None,
                "merged_pair_quality": merged_pair_quality,
                "weighted_bound_low": bound_low,
                "bound_high": 1.0,
                "bound_available": bound_available,
                "within_bounds": within,
                "violation": not within,
                "merged_brier": merged_brier,
                "merged_quality": merged_quality,
                "unchanged_category_indices": [c for c in range(k) if c != a and c != b],
            })

    violation = any(m["violation"] for m in result["merges"])
    result["status"] = "review" if (constant or has_sparse or tiny or violation) else "usable"
    result["reasons"] = [
        *(["non_evaluable_category"] if has_sparse else []),
        *(["probability_constant"] if constant else []),
        *(["tiny_weight_sum"] if tiny else []),
        *(["merge_violation"] if violation else []),
        *(["extreme_probability_records"] if extreme_records else []),
    ]
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description="Build independent reference.json")
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--reference", required=True, type=Path)
    args = parser.parse_args()

    files = load_batch_files(args.input)
    batches = [load_batch(p) for p in files]
    batches.sort(key=lambda b: (int(b.get("order") or 0),
                                str(b.get("batch_id") or b.get("id") or "")))

    seen_ids: set[str] = set()
    reference_batches = [compute_batch(b, seen_ids) for b in batches]

    seed = None
    manifest_path = args.input / "manifest.json"
    if manifest_path.exists():
        try:
            seed = json.loads(manifest_path.read_text(encoding="utf-8")).get("seed")
        except Exception:
            seed = None

    reference = {
        "schema": "pigment-reference/1",
        "generator": "tools/build_reference.py",
        "seed": seed,
        "formula": {
            "batch_brier": "sum_i w_i sum_k (p_ik - y_ik)^2 / sum_i w_i",
            "quality": "1 - brier/2",
            "category_brier": "sum_i w_i (p_ik-y_ik)^2 / W",
            "calibration_bias": "sum_i w_i (p_ik-y_ik) / W",
            "interval": "bias +/- 1.959963984540054 * sqrt(max(0,brier-bias^2)/max(1,N_eff))",
            "n_eff": "W^2 / sum_i w_i^2",
            "sparse_rule": "support_count in {0,1} -> evaluable=false with null values",
            "merge_direct": "recompute Brier on merged q=p_a+p_b and coarse label",
            "merge_bound": "weighted class-conditional quality mean <= merged pair quality <= 1",
            "tiny_weight_threshold": TINY_WEIGHT_SUM,
        },
        "batch_count": len(reference_batches),
        "unique_sample_id_across_batches": len(seen_ids),
        "batches": reference_batches,
    }

    args.reference.parent.mkdir(parents=True, exist_ok=True)
    args.reference.write_text(
        json.dumps(reference, ensure_ascii=False, separators=(",", ":")),
        encoding="utf-8")
    print(f"reference written: {args.reference} ({len(reference_batches)} batches)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
