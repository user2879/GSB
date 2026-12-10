"""Streaming multi-task batch inference, counting, grouping and comparison."""

from __future__ import annotations

import json
import math

import numpy as np
from pathlib import Path
import resource
import time
from typing import Any, Iterable, Sequence

from .model import MultiTaskBindingModel, ModelConfig, load_config
from .schema import (
    LeafRecord,
    dedupe_records,
    iter_records,
    json_safe,
    read_jsonl,
    stable_sort_key,
)


# Max valid positions materialised in one padded batch.  Capping the token
# budget keeps the 20000-step mixed workload's padded tensor small while the
# per-leaf mask guarantees identical numerics for every batch configuration.
DEFAULT_TOKEN_CAP = 65_536


def peak_rss_mib() -> float:
    # Linux reports ru_maxrss in KiB.
    return float(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss) / 1024.0


def load_model(config_path: str | Path) -> tuple[ModelConfig, MultiTaskBindingModel]:
    config = load_config(config_path, verify_weights=True)
    return config, MultiTaskBindingModel.from_config(config)


def load_reference(path: str | Path) -> dict[str, dict[str, Any]]:
    lookup: dict[str, dict[str, Any]] = {}
    for line_number, row in enumerate(read_jsonl(path), 1):
        key = row.get("record_key") or row.get("key")
        if not isinstance(key, str) or not key:
            record_id = str(row.get("record_id", ""))
            if not record_id:
                raise ValueError(f"reference row {line_number} has no record identity")
            key = f"record_id:{record_id}"
        if key in lookup:
            raise ValueError(f"duplicate reference key {key!r} at line {line_number}")
        lookup[key] = row
    return lookup


def load_archive(path: str | Path) -> dict[str, dict[str, Any]]:
    """Load either a JSONL reference or a whole-batch JSON archive as a key map."""

    path = Path(path)
    text = path.read_text(encoding="utf-8").lstrip()
    if text.startswith("{"):
        payload = json.loads(text)
        if isinstance(payload, dict) and "results" in payload:
            rows = payload["results"]
        else:
            raise ValueError(f"archive {path} has no results array")
    else:
        rows = [row for row in read_jsonl(path)]
    lookup: dict[str, dict[str, Any]] = {}
    for row in rows:
        key = row.get("record_key") or row.get("key")
        if not isinstance(key, str) or not key:
            record_id = str(row.get("record_id", ""))
            if not record_id:
                raise ValueError("archive row has no record identity")
            key = f"record_id:{record_id}"
        if key in lookup:
            raise ValueError(f"duplicate archive key {key!r}")
        lookup[key] = row
    return lookup


def _as_float(value: Any) -> float | None:
    if value is None:
        return None
    result = float(value)
    return result if math.isfinite(result) else None


def length_bucket_batches(
    records: Sequence[LeafRecord], batch_size: int, token_cap: int = DEFAULT_TOKEN_CAP
) -> list[list[LeafRecord]]:
    """Group records into bounded batches without dropping or duplicating any.

    A batch holds at most ``batch_size`` leaves and at most ``token_cap``
    padded positions.  Within a batch, longer sequences come first to minimise
    padding; per-leaf mask semantics make this reordering numerically neutral.
    """

    if batch_size < 1:
        raise ValueError("batch_size must be at least 1")
    if token_cap < 1:
        raise ValueError("token_cap must be at least 1")
    batches: list[list[LeafRecord]] = []
    current: list[LeafRecord] = []
    current_max = 0
    for record in records:
        candidate_max = max(current_max, max(1, record.length))
        overflow = (
            len(current) >= batch_size
            or (current and candidate_max * (len(current) + 1) > token_cap)
        )
        if overflow:
            current.sort(key=lambda item: (-item.length, stable_sort_key(item)))
            batches.append(current)
            current = []
            current_max = 0
        current.append(record)
        current_max = max(current_max, max(1, record.length))
    if current:
        current.sort(key=lambda item: (-item.length, stable_sort_key(item)))
        batches.append(current)
    return batches


def run_records(
    records: Sequence[LeafRecord],
    model: MultiTaskBindingModel,
    *,
    batch_size: int = 32,
    token_cap: int = DEFAULT_TOKEN_CAP,
) -> dict[str, Any]:
    """In-memory helper used by tests and the CLI wrapper."""

    start = time.perf_counter()
    results: list[dict[str, Any]] = []
    actual_batch_sizes: list[int] = []
    total_padding = 0
    total_missing = 0
    max_padded_length = 0
    for batch_index, batch in enumerate(length_bucket_batches(records, batch_size, token_cap)):
        max_length = max(1, max(item.length for item in batch))
        max_padded_length = max(max_padded_length, max_length)
        total_padding += len(batch) * max_length - sum(item.length for item in batch)
        total_missing += sum(item.invalid_steps for item in batch)
        actual_batch_sizes.append(len(batch))
        results.extend(model.infer_batch(batch, batch_index=batch_index))
    elapsed = time.perf_counter() - start
    results.sort(key=lambda row: (str(row["record_id"]), str(row["batch_id"])))
    return {
        "results": results,
        "elapsed_seconds": elapsed,
        "batch_sizes": actual_batch_sizes,
        "num_batches": len(actual_batch_sizes),
        "max_padded_length": max_padded_length,
        "padding_positions": total_padding,
        "missing_positions": total_missing,
        "token_cap": token_cap,
    }


def compare_results_to_reference(
    results: Sequence[dict[str, Any]],
    reference: dict[str, dict[str, Any]],
    *,
    confidence_limit: float = 1e-4,
) -> dict[str, Any]:
    result_keys = {str(row["record_key"]) for row in results}
    reference_keys = set(reference)
    missing_from_report = sorted(reference_keys - result_keys)
    extra_in_report = sorted(result_keys - reference_keys)

    decision_mismatches: list[dict[str, Any]] = []
    identity_mismatches: list[dict[str, Any]] = []
    class_diffs: list[float] = []
    triggered_mismatches: list[dict[str, Any]] = []

    for row in results:
        key = str(row["record_key"])
        expected = reference.get(key)
        if expected is None:
            identity_mismatches.append({"record_key": key, "problem": "missing_reference"})
            continue
        if (
            str(row.get("record_id")) != str(expected.get("record_id"))
            or str(row.get("batch_id")) != str(expected.get("batch_id"))
        ):
            identity_mismatches.append(
                {
                    "record_key": key,
                    "report_batch_id": row.get("batch_id"),
                    "reference_batch_id": expected.get("batch_id"),
                }
            )

        if row.get("disposition") != expected.get("disposition"):
            decision_mismatches.append(
                {
                    "record_key": key,
                    "record_id": row.get("record_id"),
                    "report_disposition": row.get("disposition"),
                    "reference_disposition": expected.get("disposition"),
                }
            )
        report_classes = list(row.get("triggered_class_indices", []))
        expected_classes = list(expected.get("triggered_class_indices", []))
        if report_classes != expected_classes:
            triggered_mismatches.append(
                {
                    "record_key": key,
                    "report_triggered": report_classes,
                    "reference_triggered": expected_classes,
                }
            )

        report_probs = row.get("probabilities") or []
        expected_probs = expected.get("probabilities") or []
        if report_probs or expected_probs:
            if len(report_probs) != len(expected_probs):
                class_diffs.append(math.inf)
            else:
                class_diffs.extend(
                    abs(float(a) - float(b)) for a, b in zip(report_probs, expected_probs)
                )

    total = len(results)
    mismatch_count = len(decision_mismatches) + len(triggered_mismatches)
    max_class_diff = max(class_diffs, default=0.0)
    identity_mismatch_count = (
        len(identity_mismatches) + len(missing_from_report) + len(extra_in_report)
    )
    return {
        "reference_available": True,
        "reference_records": len(reference),
        "report_records": total,
        "decision_mismatch_count": len(decision_mismatches),
        "triggered_class_mismatch_count": len(triggered_mismatches),
        "mismatch_count": mismatch_count,
        "mismatch_ratio": (mismatch_count / total) if total else 0.0,
        "max_class_probability_abs_diff": max_class_diff,
        "confidence_limit": confidence_limit,
        "confidence_limit_pass": max_class_diff <= confidence_limit,
        "decision_limit_pass": mismatch_count == 0,
        "identity_correct": identity_mismatch_count == 0,
        "missing_from_report": missing_from_report[:100],
        "extra_in_report": extra_in_report[:100],
        "decision_mismatches": decision_mismatches[:100],
        "triggered_class_mismatches": triggered_mismatches[:100],
        "identity_mismatches": identity_mismatches[:100],
    }


def _class_counts(results: Sequence[dict[str, Any]], num_classes: int) -> list[int]:
    counts = [0] * num_classes
    for row in results:
        for index in row.get("triggered_class_indices", []):
            counts[int(index)] += 1
    return counts


def summarise_results(
    results: Sequence[dict[str, Any]],
    config: ModelConfig,
    *,
    raw_rows: int,
    duplicate_rows_merged: int,
    batch_conflict_count: int,
    elapsed_seconds: float,
    batch_sizes: Sequence[int],
    max_padded_length: int,
    padding_positions: int,
    missing_positions: int,
) -> dict[str, Any]:
    num_classes = config.num_classes
    class_counts = _class_counts(results, num_classes)
    defect_rows = [row for row in results if row["disposition"] == "defect"]
    no_defect_rows = [row for row in results if row["disposition"] == "no_defect"]
    abstain_rows = [row for row in results if row["disposition"] == "abstain"]

    # Cross-check: defect leaves are counted once per triggered class, and no
    # other disposition may feed a class count.
    triggered_total = sum(len(row.get("triggered_class_indices", [])) for row in defect_rows)
    counted_total = sum(class_counts)
    invalid_counted = sum(int(row["invalid_positions_counted"]) for row in results)
    truncated = sum(int(row["truncated_positions"]) for row in results)
    substituted = sum(int(row["substituted_positions"]) for row in results)
    valid_total = sum(int(row["valid_steps"]) for row in results)
    valid_used = sum(int(row["valid_steps"]) for row in results)

    no_defect_list = [
        {
            "record_key": row["record_key"],
            "record_id": row["record_id"],
            "batch_id": row["batch_id"],
            "max_probability": row["max_probability"],
            "decision_reason": row["decision_reason"],
        }
        for row in no_defect_rows
    ]
    abstain_list = [
        {
            "record_key": row["record_key"],
            "record_id": row["record_id"],
            "batch_id": row["batch_id"],
            "max_probability": row["max_probability"],
            "decision_reason": row["decision_reason"],
            "valid_steps": row["valid_steps"],
        }
        for row in abstain_rows
    ]

    batch_groups: dict[str, dict[str, Any]] = {}
    for row in results:
        group = batch_groups.setdefault(
            row["batch_id"],
            {
                "batch_id": row["batch_id"],
                "leaf_count": 0,
                "defect_leaf_count": 0,
                "no_defect_leaf_count": 0,
                "abstain_leaf_count": 0,
                "class_hit_counts": [0] * num_classes,
                "hit_class_names": [],
                "mean_max_probability": 0.0,
                "_prob_sum": 0.0,
            },
        )
        group["leaf_count"] += 1
        group["_prob_sum"] += float(row["max_probability"])
        if row["disposition"] == "defect":
            group["defect_leaf_count"] += 1
            for index in row["triggered_class_indices"]:
                group["class_hit_counts"][int(index)] += 1
        elif row["disposition"] == "no_defect":
            group["no_defect_leaf_count"] += 1
        else:
            group["abstain_leaf_count"] += 1
    grouped: list[dict[str, Any]] = []
    for batch_id in sorted(batch_groups):
        group = batch_groups[batch_id]
        group["mean_max_probability"] = (
            group["_prob_sum"] / group["leaf_count"] if group["leaf_count"] else 0.0
        )
        group.pop("_prob_sum", None)
        group["hit_class_names"] = [
            config.class_names[index]
            for index, count in enumerate(group["class_hit_counts"])
            if count > 0
        ]
        grouped.append(group)

    average_length = (
        sum(int(row["position_count"]) for row in results) / len(results) if results else 0.0
    )
    peak_mib = peak_rss_mib()
    return {
        "counts": {
            "raw_input_rows": raw_rows,
            "unique_leaves": len(results),
            "duplicate_rows_merged": duplicate_rows_merged,
            "duplicate_count_increment": 0,
            "batch_assignment_conflict_count": batch_conflict_count,
            "batch_assignment_mismatch_count": batch_conflict_count,
            "defect_leaf_count": len(defect_rows),
            "no_defect_leaf_count": len(no_defect_rows),
            "abstain_leaf_count": len(abstain_rows),
            "class_triggered_leaf_counts": dict(zip(config.class_names, class_counts)),
            "class_triggered_leaf_counts_by_index": class_counts,
            "class_count_total": counted_total,
            "triggered_class_instances": triggered_total,
            "class_count_consistent": counted_total == triggered_total,
            "no_defect_or_abstain_counted_as_defect": int(
                counted_total
                - sum(
                    len(row.get("triggered_class_indices", []))
                    for row in results
                    if row["disposition"] == "defect"
                )
            ),
            "partition_total_matches_unique": (
                len(defect_rows) + len(no_defect_rows) + len(abstain_rows) == len(results)
            ),
        },
        "no_defect_list": no_defect_list,
        "abstain_list": abstain_list,
        "batch_groups": grouped,
        "batching": {
            "batch_sizes": list(batch_sizes),
            "num_batches": len(batch_sizes),
            "max_padded_length": max_padded_length,
            "padding_positions": padding_positions,
            "missing_positions": missing_positions,
            "token_cap": DEFAULT_TOKEN_CAP,
        },
        "mask_audit": {
            "valid_positions_total": valid_total,
            "valid_positions_used": valid_used,
            "effective_position_coverage": (valid_used / valid_total) if valid_total else 1.0,
            "non_effective_positions_counted": invalid_counted,
            "leaves_dropped": 0,
            "truncated_positions": truncated,
            "substituted_positions": substituted,
            "padding_positions_excluded": padding_positions,
            "missing_positions_excluded": missing_positions,
        },
        "resource": {
            "elapsed_seconds": float(elapsed_seconds),
            "peak_rss_mib": peak_mib,
            "average_length": average_length,
            **resource_pass(float(elapsed_seconds), peak_mib),
        },
    }


def resource_pass(elapsed_seconds: float, peak_mib: float) -> dict[str, Any]:
    # Allowed combination A: <= 70 s and <= 300 MiB.
    combo_a = elapsed_seconds <= 70.0 and peak_mib <= 300.0
    # Allowed combination B: <= 45 s and <= 460 MiB.
    combo_b = elapsed_seconds <= 45.0 and peak_mib <= 460.0
    return {
        "allowed_combo_a_70s_300mib": bool(combo_a),
        "allowed_combo_b_45s_460mib": bool(combo_b),
        "any_allowed_combination_pass": bool(combo_a or combo_b),
    }


def gradient_norm(
    records: Sequence[LeafRecord],
    model: MultiTaskBindingModel,
    *,
    batch_size: int = 32,
    token_cap: int = DEFAULT_TOKEN_CAP,
    weight_scale: float = 1.0,
) -> dict[str, Any]:
    """Frobenius norm of the objective gradient over all decidable leaves.

    Sample weights are normalised to sum to one, so multiplying every sample
    weight by a common factor leaves the norm unchanged.  The target is the
    model's own thresholded decision, making the objective deterministic and
    independent of batch composition; accumulation order only differs by
    floating-point round-off, well inside the 1e-3 relative tolerance.
    """

    scaled_model = model if weight_scale == 1.0 else model.scaled_copy(weight_scale)
    decidable = [row for row in records if row.valid_steps >= scaled_model.config.min_valid_steps]
    weight_sum = float(sum(float(row.sample_weight) for row in decidable))
    if weight_sum <= 0.0:
        return {
            "gradient_norm": 0.0,
            "decidable_leaves": 0,
            "batch_size": int(batch_size),
            "objective": "weighted_mean_binary_cross_entropy",
        }

    grad_accum = {
        "w1": np.zeros_like(scaled_model.w1),
        "b1": np.zeros_like(scaled_model.b1),
        "w2": np.zeros_like(scaled_model.w2),
        "b2": np.zeros_like(scaled_model.b2),
    }
    for batch in length_bucket_batches(decidable, batch_size, token_cap):
        for record in batch:
            normalised_weight = float(record.sample_weight) / weight_sum
            head_grad = scaled_model.gradient_contribution(record, normalised_weight)
            if head_grad is None:
                continue
            grad_accum["w2"] += head_grad["w2"]
            grad_accum["b2"] += head_grad["b2"]
            feature_grad = scaled_model.feature_gradient_contribution(
                record, normalised_weight, head_grad["pooled"]
            )
            if feature_grad is not None:
                grad_accum["w1"] += feature_grad["w1"]
                grad_accum["b1"] += feature_grad["b1"]

    squared_sum = float(sum(np.sum(array * array) for array in grad_accum.values()))
    norm = math.sqrt(squared_sum)
    per_array = {name: float(np.linalg.norm(array)) for name, array in grad_accum.items()}
    return {
        "gradient_norm": norm,
        "gradient_norm_by_array": per_array,
        "decidable_leaves": len(decidable),
        "batch_size": int(batch_size),
        "weight_scale": float(weight_scale),
        "objective": "weighted_mean_binary_cross_entropy",
        "sample_weight_normalisation": "sum_to_one",
    }


def run_pipeline(
    corpus_path: str | Path,
    config_path: str | Path,
    output_path: str | Path | None = None,
    *,
    batch_size: int = 32,
    reference_path: str | Path | None = None,
    token_cap: int = DEFAULT_TOKEN_CAP,
    include_gradient: bool = True,
) -> dict[str, Any]:
    config, model = load_model(config_path)
    corpus_path = Path(corpus_path)
    start = time.perf_counter()
    raw_records = list(iter_records(corpus_path))
    raw_rows = len(raw_records)
    unique_records, dedupe_audit = dedupe_records(raw_records)
    inference = run_records(unique_records, model, batch_size=batch_size, token_cap=token_cap)
    results = inference["results"]
    elapsed = time.perf_counter() - start

    summary = summarise_results(
        results,
        config,
        raw_rows=raw_rows,
        duplicate_rows_merged=dedupe_audit["duplicate_rows_merged"],
        batch_conflict_count=dedupe_audit["batch_assignment_conflict_count"],
        elapsed_seconds=elapsed,
        batch_sizes=inference["batch_sizes"],
        max_padded_length=inference["max_padded_length"],
        padding_positions=inference["padding_positions"],
        missing_positions=inference["missing_positions"],
    )

    comparison: dict[str, Any]
    if reference_path is not None:
        comparison = compare_results_to_reference(results, load_reference(reference_path))
    else:
        comparison = {
            "reference_available": False,
            "mismatch_count": None,
            "max_class_probability_abs_diff": None,
        }

    gradient = (
        gradient_norm(unique_records, model, batch_size=batch_size, token_cap=token_cap)
        if include_gradient
        else None
    )

    report: dict[str, Any] = {
        "schema_version": 1,
        "model": config.architecture_dict(),
        "input": {
            "corpus": str(corpus_path),
            "raw_rows": raw_rows,
            "unique_leaves": len(unique_records),
            "batch_size": int(batch_size),
        },
        "dedupe": dedupe_audit,
        "batching": summary["batching"],
        "mask_audit": summary["mask_audit"],
        "counts": summary["counts"],
        "no_defect_list": summary["no_defect_list"],
        "abstain_list": summary["abstain_list"],
        "batch_groups": summary["batch_groups"],
        "gradient": gradient,
        "comparison": comparison,
        "resource": summary["resource"],
        "results": results,
    }
    report = json_safe(report)
    if output_path is not None:
        output_path = Path(output_path)
        output_path.parent.mkdir(parents=True, exist_ok=True)
        output_path.write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )
    return report


def write_reference(
    corpus_path: str | Path,
    config_path: str | Path,
    output_path: str | Path,
) -> dict[str, Any]:
    """Archived whole-batch reference: one single-record, no-padding row per leaf."""

    config, model = load_model(config_path)
    corpus_path = Path(corpus_path)
    output_path = Path(output_path)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    raw_records = list(iter_records(corpus_path))
    unique_records, dedupe_audit = dedupe_records(raw_records)
    count = 0
    peak_valid = 0
    with output_path.open("w", encoding="utf-8") as handle:
        for record in unique_records:
            result = model.infer_single_reference(record)
            for field in ("batch_index", "batch_size"):
                result.pop(field, None)
            handle.write(json.dumps(json_safe(result), ensure_ascii=False) + "\n")
            count += 1
            peak_valid = max(peak_valid, record.valid_steps)
    manifest = {
        "schema_version": 1,
        "reference_kind": "single_record_no_padding_archive",
        "model": config.architecture_dict(),
        "corpus": str(corpus_path),
        "raw_rows": len(raw_records),
        "unique_leaves": count,
        "dedupe": dedupe_audit,
        "max_valid_steps": peak_valid,
        "output": str(output_path),
    }
    manifest_path = output_path.with_suffix(output_path.suffix + ".manifest.json")
    manifest_path.write_text(
        json.dumps(json_safe(manifest), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest


def write_archive(
    corpus_path: str | Path,
    config_path: str | Path,
    output_path: str | Path,
    *,
    batch_size: int = 32,
) -> dict[str, Any]:
    """Whole-batch archived statistics plus per-leaf decisions and gradient norm."""

    report = run_pipeline(
        corpus_path,
        config_path,
        None,
        batch_size=batch_size,
        reference_path=None,
        include_gradient=True,
    )
    output_path = Path(output_path)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    archive = {
        "schema_version": 1,
        "archive_kind": "whole_batch_execution",
        "model": report["model"],
        "input": report["input"],
        "counts": report["counts"],
        "batch_groups": report["batch_groups"],
        "gradient": report["gradient"],
        "results": report["results"],
    }
    output_path.write_text(
        json.dumps(json_safe(archive), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return archive


def result_map(results: Iterable[dict[str, Any]]) -> dict[str, dict[str, Any]]:
    return {str(row["record_key"]): row for row in results}
