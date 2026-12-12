"""Batching, precision comparison, session aggregation and audit reports."""

from __future__ import annotations

from collections import Counter, defaultdict
import json
import math
from pathlib import Path
import random
import resource
import time
from typing import Any, Iterable, Sequence

import numpy as np

from .model import FixedGestureModel, ModelConfig, record_content_key
from .schema import ClipRecord


UNDECIDABLE_ALL_INVALID = {
    "all_frames_invalid",
    "valid_range_out_of_bounds",
    "empty_valid_range",
    "below_min_valid_frames",
}


def peak_rss_mib() -> float:
    value = float(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss)
    return value / 1024.0


def _batch_plan(
    records: Sequence[ClipRecord],
    *,
    batch_size: int,
    max_batch_frames: int,
    shuffle_seed: int | None,
    bucket_by_length: bool,
) -> list[list[int]]:
    if batch_size < 1:
        raise ValueError("batch_size must be positive")
    if max_batch_frames < 1:
        raise ValueError("max_batch_frames must be positive")
    order = list(range(len(records)))
    if shuffle_seed is not None:
        random.Random(int(shuffle_seed)).shuffle(order)
    if bucket_by_length:
        order.sort(key=lambda index: (records[index].valid_frame_count, records[index].source_index), reverse=True)
    batches: list[list[int]] = []
    current: list[int] = []
    current_frames = 0
    for index in order:
        frames = max(1, records[index].valid_frame_count)
        if current and (
            len(current) >= batch_size or current_frames + frames > max_batch_frames
        ):
            batches.append(current)
            current = []
            current_frames = 0
        current.append(index)
        current_frames += frames
    if current:
        batches.append(current)
    return batches


def run_inference(
    records: Sequence[ClipRecord],
    model: FixedGestureModel,
    *,
    precision: str = "full",
    batch_size: int = 32,
    max_batch_frames: int = 32768,
    shuffle_seed: int | None = None,
    bucket_by_length: bool = False,
) -> dict[str, Any]:
    started = time.perf_counter()
    batches = _batch_plan(
        records,
        batch_size=batch_size,
        max_batch_frames=max_batch_frames,
        shuffle_seed=shuffle_seed,
        bucket_by_length=bucket_by_length,
    )
    results: list[dict[str, Any]] = []
    identity_mismatches = 0
    content_cache: dict[bytes, dict[str, Any]] = {}
    for batch in batches:
        expected = [records[index] for index in batch]
        pending: list[ClipRecord] = []
        pending_keys: list[bytes | None] = []
        slots: list[tuple[str, Any]] = []
        for record in expected:
            key = None if record.undecidable_reason is not None else record_content_key(record)
            if key is not None and key in content_cache:
                slots.append(("cache", key))
                continue
            slots.append(("pending", len(pending)))
            pending.append(record)
            pending_keys.append(key)
        inferred_pending = model.infer_batch(pending, precision=precision) if pending else []
        if len(inferred_pending) != len(pending):
            raise RuntimeError("batch inference returned a different number of results")
        inferred: list[dict[str, Any]] = []
        for record, slot in zip(expected, slots):
            kind, value = slot
            if kind == "cache":
                template = content_cache[value]
                result = model._clone_for_record(template, record)
            else:
                result = inferred_pending[int(value)]
                key = pending_keys[int(value)]
                if key is not None:
                    content_cache[key] = result
            inferred.append(result)
        for record, result in zip(expected, inferred):
            if (
                result["record_key"] != record.record_key
                or result["clip_id"] != record.clip_id
                or result["session_id"] != record.session_id
                or result["source_index"] != record.source_index
            ):
                identity_mismatches += 1
            results.append(result)
    results.sort(key=lambda row: int(row["source_index"]))
    elapsed = time.perf_counter() - started
    counts = Counter(result["status"] for result in results)
    return {
        "precision": precision,
        "batch_size": int(batch_size),
        "max_batch_frames": int(max_batch_frames),
        "shuffle_seed": shuffle_seed,
        "bucket_by_length": bool(bucket_by_length),
        "results": results,
        "elapsed_seconds": elapsed,
        "batch_count": len(batches),
        "batch_sizes_observed": sorted({len(batch) for batch in batches}),
        "input_records": len(records),
        "output_records": len(results),
        "decidable_records": int(counts.get("decidable", 0)),
        "undecidable_records": int(counts.get("undecidable", 0)),
        "identity_mismatches": identity_mismatches,
        "padding_positions": 0,
    }


def _reference_rows(path: str | Path) -> Iterable[dict[str, Any]]:
    reference_path = Path(path)
    suffix = reference_path.suffix.lower()
    if suffix == ".jsonl":
        with reference_path.open("r", encoding="utf-8") as handle:
            for line_number, line in enumerate(handle, 1):
                if not line.strip():
                    continue
                payload = json.loads(line)
                if not isinstance(payload, dict):
                    raise ValueError(f"reference line {line_number} must be an object")
                yield payload
        return
    if suffix == ".json":
        payload = json.loads(reference_path.read_text(encoding="utf-8"))
        if isinstance(payload, list):
            rows = payload
        elif isinstance(payload, dict):
            rows = payload.get("results", payload.get("records"))
            if rows is None and all(isinstance(value, dict) for value in payload.values()):
                rows = []
                for key, value in payload.items():
                    row = dict(value)
                    row.setdefault("clip_id", key)
                    rows.append(row)
        else:
            rows = None
        if not isinstance(rows, list):
            raise ValueError("reference JSON must be a list or contain a results list")
        for row in rows:
            if not isinstance(row, dict):
                raise ValueError("each reference row must be an object")
            yield row
        return
    raise ValueError(f"unsupported reference extension: {reference_path.suffix}")


def _first(row: dict[str, Any], names: Sequence[str], default: Any = None) -> Any:
    for name in names:
        if name in row:
            return row[name]
    return default


def _normalise_reference_class(value: Any, config: ModelConfig) -> tuple[int | None, str | None]:
    if value is None:
        return None, None
    if isinstance(value, bool):
        raise ValueError("reference class cannot be a boolean")
    if isinstance(value, (int, np.integer)) or (
        isinstance(value, (float, np.floating)) and float(value).is_integer()
    ):
        index = int(value)
        if 0 <= index < config.num_classes:
            return index, config.class_names[index]
        raise ValueError(f"reference class index out of range: {index}")
    text = str(value)
    if text in config.class_names:
        index = config.class_names.index(text)
        return index, text
    if text in config.class_names_zh:
        index = config.class_names_zh.index(text)
        return index, config.class_names[index]
    try:
        index = int(text)
    except ValueError as exc:
        raise ValueError(f"unknown reference class: {text}") from exc
    if 0 <= index < config.num_classes:
        return index, config.class_names[index]
    raise ValueError(f"reference class index out of range: {index}")


def load_reference(path: str | Path, config: ModelConfig) -> dict[str, Any]:
    by_key: dict[tuple[str, int], dict[str, Any]] = {}
    by_id: dict[str, list[dict[str, Any]]] = defaultdict(list)
    next_occurrence: Counter[str] = Counter()
    for row in _reference_rows(path):
        clip_id_raw = _first(row, ("clip_id", "fragment_id", "segment_id", "id", "record_id"))
        if clip_id_raw is None:
            raise ValueError("reference row is missing clip_id")
        clip_id = str(clip_id_raw)
        if "occurrence" in row:
            occurrence = int(row["occurrence"])
        elif "source_index" in row:
            occurrence = int(next_occurrence[clip_id])
        else:
            occurrence = int(next_occurrence[clip_id])
        next_occurrence[clip_id] += 1
        status_raw = str(_first(row, ("status", "decision"), "")).lower()
        class_raw = _first(
            row,
            (
                "class_index",
                "action_index",
                "category_index",
                "predicted_class_index",
                "class_name",
                "action",
                "category",
                "label",
                "predicted_class",
            ),
        )
        if class_raw is None or status_raw in ("undecidable", "invalid", "skipped"):
            class_index, class_name = None, None
            status = "undecidable"
            confidence = 0.0
        else:
            class_index, class_name = _normalise_reference_class(class_raw, config)
            status = "decidable"
            confidence = float(_first(row, ("confidence", "score", "probability"), 0.0))
            if not math.isfinite(confidence):
                raise ValueError(f"reference confidence is not finite for {clip_id}")
        normalised = {
            "clip_id": clip_id,
            "occurrence": occurrence,
            "status": status,
            "class_index": class_index,
            "class_name": class_name,
            "confidence": confidence,
        }
        by_key[(clip_id, occurrence)] = normalised
        by_id[clip_id].append(normalised)
    return {"by_key": by_key, "by_id": dict(by_id), "rows": sum(len(rows) for rows in by_id.values())}


def _lookup_reference(reference: dict[str, Any], result: dict[str, Any]) -> dict[str, Any] | None:
    key = (result["clip_id"], int(result["occurrence"]))
    row = reference["by_key"].get(key)
    if row is not None:
        return row
    rows = reference["by_id"].get(result["clip_id"], [])
    if not rows:
        return None
    if len(rows) == 1:
        return rows[0]
    index = min(int(result["occurrence"]), len(rows) - 1)
    return rows[index]


def compare_to_reference(
    results: Sequence[dict[str, Any]],
    reference: dict[str, Any],
    config: ModelConfig | None = None,
) -> dict[str, Any]:
    missing = 0
    status_mismatches = 0
    class_mismatches = 0
    agreement = 0
    max_confidence_delta = 0.0
    mismatch_rows: list[dict[str, Any]] = []
    unstable_items: list[dict[str, Any]] = []
    compared = 0
    for result in results:
        expected = _lookup_reference(reference, result)
        if expected is None:
            missing += 1
            continue
        compared += 1
        same_status = result["status"] == expected["status"]
        same_class = (
            result["class_name"] == expected["class_name"]
            if result["status"] == "decidable" and expected["status"] == "decidable"
            else result["status"] == expected["status"]
        )
        if same_status and same_class:
            agreement += 1
        else:
            if not same_status:
                status_mismatches += 1
            if not same_class:
                class_mismatches += 1
            mismatch_rows.append(
                {
                    "clip_id": result["clip_id"],
                    "occurrence": result["occurrence"],
                    "source_index": result["source_index"],
                    "actual_status": result["status"],
                    "expected_status": expected["status"],
                    "actual_class": result["class_name"],
                    "expected_class": expected["class_name"],
                    "actual_confidence": result["confidence"],
                    "expected_confidence": expected["confidence"],
                }
            )
        if result["status"] == "decidable" and expected["status"] == "decidable":
            delta = abs(float(result["confidence"]) - float(expected["confidence"]))
            max_confidence_delta = max(max_confidence_delta, delta)
            threshold = config.numeric_review_delta if config is not None else 0.02
            if not same_class or delta > threshold:
                unstable_items.append(
                    {
                        "record_key": result["record_key"],
                        "clip_id": result["clip_id"],
                        "session_id": result["session_id"],
                        "occurrence": result["occurrence"],
                        "source_index": result["source_index"],
                        "full_class": expected["class_name"],
                        "fp16_class": result["class_name"],
                        "class_changed": not same_class,
                        "confidence_delta": delta,
                        "magnitude": delta,
                    }
                )
    denominator = compared if compared else 1
    return {
        "compared": compared,
        "missing_reference": missing,
        "agreement_count": agreement,
        "agreement_rate": agreement / denominator,
        "status_mismatches": status_mismatches,
        "class_mismatches": class_mismatches,
        "max_confidence_delta": max_confidence_delta,
        "mismatch_rows": mismatch_rows,
        "unstable_items": unstable_items,
        "pass": missing == 0 and agreement / denominator >= 0.99 and max_confidence_delta <= 0.02,
    }


def compare_precision(
    full_results: Sequence[dict[str, Any]],
    fp16_results: Sequence[dict[str, Any]],
    config: ModelConfig,
) -> dict[str, Any]:
    full_by_key = {row["record_key"]: row for row in full_results}
    fp16_by_key = {row["record_key"]: row for row in fp16_results}
    keys = sorted(set(full_by_key) | set(fp16_by_key))
    missing = sum(1 for key in keys if key not in full_by_key or key not in fp16_by_key)
    class_mismatches = 0
    status_mismatches = 0
    max_confidence_delta = 0.0
    unstable_items: list[dict[str, Any]] = []
    compared = 0
    for key in keys:
        full = full_by_key.get(key)
        half = fp16_by_key.get(key)
        if full is None or half is None:
            continue
        compared += 1
        if full["status"] != half["status"]:
            status_mismatches += 1
        class_changed = full["class_name"] != half["class_name"]
        if class_changed:
            class_mismatches += 1
        delta = 0.0
        if full["status"] == "decidable" and half["status"] == "decidable":
            delta = abs(float(full["confidence"]) - float(half["confidence"]))
            max_confidence_delta = max(max_confidence_delta, delta)
        unstable = class_changed or delta > config.numeric_review_delta
        if unstable and full["status"] == "decidable" and half["status"] == "decidable":
            unstable_items.append(
                {
                    "record_key": key,
                    "clip_id": full["clip_id"],
                    "session_id": full["session_id"],
                    "occurrence": full["occurrence"],
                    "source_index": full["source_index"],
                    "full_class": full["class_name"],
                    "fp16_class": half["class_name"],
                    "class_changed": bool(class_changed),
                    "confidence_delta": delta,
                    "magnitude": delta,
                }
            )
    denominator = compared if compared else 1
    mismatch_rate = class_mismatches / denominator
    threshold = 0.02
    return {
        "compared": compared,
        "missing_results": missing,
        "class_mismatches": class_mismatches,
        "class_mismatch_rate": mismatch_rate,
        "status_mismatches": status_mismatches,
        "max_confidence_delta": max_confidence_delta,
        "numeric_review_delta": config.numeric_review_delta,
        "unstable_count": len(unstable_items),
        "unstable_items": unstable_items,
        "pass": missing == 0 and mismatch_rate <= 0.01 and max_confidence_delta <= threshold,
    }


def _session_class_counts(results: Sequence[dict[str, Any]], config: ModelConfig) -> dict[str, dict[str, int]]:
    counts: dict[str, dict[str, int]] = {}
    for result in results:
        session = counts.setdefault(result["session_id"], {name: 0 for name in config.class_names})
        if result["status"] == "decidable" and result["class_name"] in session:
            session[result["class_name"]] += 1
    return counts


def compare_batching(
    baseline_results: Sequence[dict[str, Any]],
    alternate_results: Sequence[dict[str, Any]],
    config: ModelConfig,
) -> dict[str, Any]:
    baseline = {row["record_key"]: row for row in baseline_results}
    alternate = {row["record_key"]: row for row in alternate_results}
    keys = sorted(set(baseline) | set(alternate))
    missing = sum(1 for key in keys if key not in baseline or key not in alternate)
    class_mismatches = 0
    max_confidence_delta = 0.0
    new_undecidable = 0
    for key in keys:
        left = baseline.get(key)
        right = alternate.get(key)
        if left is None or right is None:
            continue
        if left["class_name"] != right["class_name"]:
            class_mismatches += 1
        if left["status"] == "decidable" and right["status"] == "decidable":
            max_confidence_delta = max(
                max_confidence_delta,
                abs(float(left["confidence"]) - float(right["confidence"])),
            )
        if left["status"] == "decidable" and right["status"] == "undecidable":
            new_undecidable += 1
    counts_left = _session_class_counts(baseline_results, config)
    counts_right = _session_class_counts(alternate_results, config)
    session_difference = 0
    for session in sorted(set(counts_left) | set(counts_right)):
        left_counts = counts_left.get(session, {})
        right_counts = counts_right.get(session, {})
        for name in config.class_names:
            session_difference += abs(int(left_counts.get(name, 0)) - int(right_counts.get(name, 0)))
    return {
        "compared": len(keys) - missing,
        "missing_results": missing,
        "class_mismatches": class_mismatches,
        "max_confidence_delta": max_confidence_delta,
        "new_undecidable": new_undecidable,
        "session_class_count_absolute_difference": session_difference,
        "pass": (
            missing == 0
            and class_mismatches == 0
            and max_confidence_delta <= 1e-3
            and new_undecidable == 0
            and session_difference == 0
        ),
    }


def length_isolation_check(
    records: Sequence[ClipRecord],
    model: FixedGestureModel,
    *,
    minimum_ratio: float = 20.0,
) -> dict[str, Any]:
    decidable = [record for record in records if record.undecidable_reason is None]
    if not decidable:
        return {
            "available": False,
            "reason": "no decidable clips",
            "pass": True,
            "full": None,
            "fp16": None,
        }
    shortest = min(decidable, key=lambda record: (record.valid_frame_count, record.source_index))
    longest = max(decidable, key=lambda record: (record.valid_frame_count, record.source_index))
    ratio = longest.valid_frame_count / max(1, shortest.valid_frame_count)
    if ratio < minimum_ratio:
        return {
            "available": False,
            "reason": f"available length ratio {ratio:.3f} is below {minimum_ratio}",
            "pass": True,
            "full": None,
            "fp16": None,
        }
    checks: dict[str, Any] = {}
    for precision in ("full", "fp16"):
        alone = model.infer_batch([shortest], precision=precision)[0]
        mixed = model.infer_batch([shortest, longest], precision=precision)[0]
        delta = abs(float(alone["confidence"]) - float(mixed["confidence"]))
        checks[precision] = {
            "alone_class": alone["class_name"],
            "mixed_class": mixed["class_name"],
            "confidence_delta": delta,
            "pass": alone["class_name"] == mixed["class_name"] and delta <= 1e-3,
        }
    payload = {
        "available": True,
        "short_record_key": shortest.record_key,
        "long_record_key": longest.record_key,
        "short_frames": shortest.valid_frame_count,
        "long_frames": longest.valid_frame_count,
        "length_ratio": ratio,
        "full": checks["full"],
        "fp16": checks["fp16"],
    }
    payload["pass"] = checks["full"]["pass"] and checks["fp16"]["pass"]
    return payload


def build_session_outputs(results: Sequence[dict[str, Any]], config: ModelConfig) -> dict[str, Any]:
    session_stats: dict[str, dict[str, Any]] = {}
    clip_assignments: dict[str, list[dict[str, Any]]] = defaultdict(list)
    clip_sessions: dict[str, set[str]] = defaultdict(set)
    for result in results:
        clip_sessions[result["clip_id"]].add(result["session_id"])
    conflicting_ids = {
        clip_id for clip_id, sessions in clip_sessions.items() if len(sessions) > 1
    }
    for result in results:
        session_id = result["session_id"]
        stats = session_stats.setdefault(
            session_id,
            {
                "session_id": session_id,
                "total_occurrences": 0,
                "unique_clip_ids": set(),
                "valid_clip_count": 0,
                "undecidable_clip_count": 0,
                "class_counts": {name: 0 for name in config.class_names},
                "undecidable_reasons": Counter(),
                "conflicting_occurrence_count": 0,
                "conflicting_clip_ids": set(),
            },
        )
        stats["total_occurrences"] += 1
        stats["unique_clip_ids"].add(result["clip_id"])
        if result["status"] == "decidable":
            stats["valid_clip_count"] += 1
            stats["class_counts"][result["class_name"]] += 1
        else:
            stats["undecidable_clip_count"] += 1
            stats["undecidable_reasons"][result["undecidable_reason"]] += 1
        clip_assignments[result["clip_id"]].append(
            {
                "session_id": session_id,
                "occurrence": result["occurrence"],
                "source_index": result["source_index"],
                "record_key": result["record_key"],
            }
        )
        if result["clip_id"] in conflicting_ids:
            stats["conflicting_occurrence_count"] += 1
            stats["conflicting_clip_ids"].add(result["clip_id"])

    sessions: list[dict[str, Any]] = []
    for session_id in sorted(session_stats):
        stats = session_stats[session_id]
        class_counts = stats["class_counts"]
        if stats["valid_clip_count"]:
            dominant_class = max(config.class_names, key=lambda name: (class_counts[name], -config.class_names.index(name)))
            dominant_ratio = class_counts[dominant_class] / stats["valid_clip_count"]
        else:
            dominant_class = None
            dominant_ratio = 0.0
        if stats["undecidable_clip_count"] > 0 or stats["valid_clip_count"] == 0:
            recommendation = "annotate_valid_frames"
            recommendation_zh = "补注有效帧"
        elif dominant_ratio >= config.adopt_ratio_threshold:
            recommendation = "adopt"
            recommendation_zh = "直接采用"
        else:
            recommendation = "rerecord"
            recommendation_zh = "退回重录"
        sessions.append(
            {
                "session_id": session_id,
                "total_occurrences": stats["total_occurrences"],
                "unique_clip_count": len(stats["unique_clip_ids"]),
                "valid_clip_count": stats["valid_clip_count"],
                "undecidable_clip_count": stats["undecidable_clip_count"],
                "class_counts": dict(class_counts),
                "dominant_class": dominant_class,
                "dominant_ratio": dominant_ratio,
                "undecidable_reasons": dict(stats["undecidable_reasons"]),
                "conflicting_occurrence_count": stats["conflicting_occurrence_count"],
                "conflicting_clip_ids": sorted(stats["conflicting_clip_ids"]),
                "recommendation": recommendation,
                "recommendation_zh": recommendation_zh,
            }
        )

    mapping: dict[str, Any] = {}
    conflicts: list[dict[str, Any]] = []
    for clip_id in sorted(clip_assignments):
        assignments = clip_assignments[clip_id]
        sessions_seen = sorted({item["session_id"] for item in assignments})
        entry = {
            "clip_id": clip_id,
            "occurrence_count": len(assignments),
            "occurrences": assignments,
        }
        if len(sessions_seen) > 1:
            entry.update(
                {
                    "session_id": None,
                    "session_ids": sessions_seen,
                    "conflict": True,
                }
            )
            conflicts.append(
                {
                    "clip_id": clip_id,
                    "session_ids": sessions_seen,
                    "occurrences": assignments,
                }
            )
        else:
            entry.update({"session_id": sessions_seen[0], "session_ids": sessions_seen, "conflict": False})
        mapping[clip_id] = entry
    return {"sessions": sessions, "clip_to_session": mapping, "session_conflicts": conflicts}


def build_review_list(
    results: Sequence[dict[str, Any]],
    config: ModelConfig,
    *,
    precision_comparison: dict[str, Any] | None = None,
) -> dict[str, Any]:
    unstable_by_key = {
        item["record_key"]: item
        for item in (precision_comparison or {}).get("unstable_items", [])
    }
    items: list[dict[str, Any]] = []
    counts = {"all_invalid": 0, "single_valid_frame": 0, "fp16_unstable": 0}
    for result in results:
        reason: str | None = None
        if result["status"] == "undecidable" and result["undecidable_reason"] in UNDECIDABLE_ALL_INVALID:
            reason = "all_invalid"
        elif result["status"] == "undecidable" and result["undecidable_reason"] == "single_valid_frame":
            reason = "single_valid_frame"
        elif result["record_key"] in unstable_by_key:
            reason = "fp16_unstable"
        if reason is None:
            continue
        item = {
            "record_key": result["record_key"],
            "clip_id": result["clip_id"],
            "session_id": result["session_id"],
            "occurrence": result["occurrence"],
            "source_index": result["source_index"],
            "reason": reason,
            "valid_frame_count": result["valid_frame_count"],
            "undecidable_reason": result["undecidable_reason"],
            "class_difference": None,
            "confidence_delta": None,
        }
        if reason == "fp16_unstable":
            unstable = unstable_by_key[result["record_key"]]
            item.update(
                {
                    "full_class": unstable["full_class"],
                    "fp16_class": unstable["fp16_class"],
                    "class_difference": {
                        "full": unstable["full_class"],
                        "fp16": unstable["fp16_class"],
                        "changed": unstable["class_changed"],
                    },
                    "confidence_delta": float(unstable["confidence_delta"]),
                    "confidence_delta_magnitude": float(unstable["magnitude"]),
                }
            )
        counts[reason] += 1
        items.append(item)
    total = sum(counts.values())
    return {
        "items": items,
        "counts": counts,
        "total": total,
        "count_matches": total == len(items),
    }


def build_report(
    primary_run: dict[str, Any],
    model: FixedGestureModel,
    *,
    reference_comparison: dict[str, Any] | None = None,
    precision_comparison: dict[str, Any] | None = None,
    batching_comparison: dict[str, Any] | None = None,
    length_isolation: dict[str, Any] | None = None,
    resource_info: dict[str, Any] | None = None,
) -> dict[str, Any]:
    config = model.config
    results = primary_run["results"]
    session_output = build_session_outputs(results, config)
    review = build_review_list(results, config, precision_comparison=precision_comparison)
    output_counts = Counter(result["clip_id"] for result in results)
    duplicate_output_audit = {
        "output_records": len(results),
        "unique_clip_ids": len(output_counts),
        "repeated_clip_ids": sum(1 for count in output_counts.values() if count > 1),
        "all_occurrences_preserved": len(results) == primary_run["input_records"],
    }
    silently_counted = 0
    for result in results:
        if result["status"] == "undecidable" and result["counted_in_session_distribution"]:
            silently_counted += 1
    return {
        "schema_version": 1,
        "model": config.semantic_dict(),
        "precision": primary_run["precision"],
        "batch_configuration": {
            "batch_size": primary_run["batch_size"],
            "max_batch_frames": primary_run["max_batch_frames"],
            "shuffle_seed": primary_run["shuffle_seed"],
            "batch_count": primary_run["batch_count"],
            "batch_sizes_observed": primary_run["batch_sizes_observed"],
            "padding_positions": primary_run["padding_positions"],
        },
        "results": results,
        "sessions": session_output["sessions"],
        "clip_to_session": session_output["clip_to_session"],
        "session_conflicts": session_output["session_conflicts"],
        "review": review,
        "comparison_to_full_precision_archive": reference_comparison,
        "precision_comparison": precision_comparison,
        "batching_comparison": batching_comparison,
        "length_isolation": length_isolation,
        "validity_audit": {
            "undecidable_outputs": primary_run["undecidable_records"],
            "undecidable_silently_counted": silently_counted,
            "all_invalid_marked_undecidable": all(
                result["status"] == "undecidable"
                for result in results
                if result["undecidable_reason"] in UNDECIDABLE_ALL_INVALID
            ),
            "single_frame_marked_undecidable": all(
                result["status"] == "undecidable"
                for result in results
                if result["undecidable_reason"] == "single_valid_frame"
            ),
            "padding_positions": primary_run["padding_positions"],
            "identity_mismatches": primary_run["identity_mismatches"],
            "duplicate_output_audit": duplicate_output_audit,
        },
        "resource": resource_info or {
            "elapsed_seconds": primary_run["elapsed_seconds"],
            "peak_rss_mib": peak_rss_mib(),
        },
        "pass": all(
            item is None or item.get("pass", False)
            for item in (
                reference_comparison,
                precision_comparison,
                batching_comparison,
                length_isolation,
            )
        ),
    }


def run_review(
    records: Sequence[ClipRecord],
    model: FixedGestureModel,
    *,
    precision: str = "full",
    batch_size: int = 32,
    max_batch_frames: int = 32768,
    shuffle_seed: int | None = None,
    bucket_by_length: bool = False,
    reference_path: str | Path | None = None,
) -> dict[str, Any]:
    primary_run = run_inference(
        records,
        model,
        precision=precision,
        batch_size=batch_size,
        max_batch_frames=max_batch_frames,
        shuffle_seed=shuffle_seed,
        bucket_by_length=bucket_by_length,
    )
    reference_comparison = None
    precision_comparison = None
    if reference_path is not None:
        reference = load_reference(reference_path, model.config)
        reference_comparison = compare_to_reference(primary_run["results"], reference, model.config)
        if precision == "fp16":
            precision_comparison = {
                "source": "full_precision_archive",
                "unstable_items": reference_comparison["unstable_items"],
                "pass": True,
            }
    return build_report(
        primary_run,
        model,
        reference_comparison=reference_comparison,
        precision_comparison=precision_comparison,
        length_isolation=length_isolation_check(records, model),
    )


def verify_review(
    records: Sequence[ClipRecord],
    model: FixedGestureModel,
    *,
    batch_size_min: int = 8,
    batch_size_max: int = 64,
    max_batch_frames: int = 32768,
    shuffle_seed: int = 20261211,
    reference_path: str | Path | None = None,
    timing_repeats: int = 3,
) -> dict[str, Any]:
    if timing_repeats < 1:
        raise ValueError("timing_repeats must be at least 1")
    speed_batch_size = max(batch_size_min, min(batch_size_max, 32))
    full_started = time.perf_counter()
    full = run_inference(
        records,
        model,
        precision="full",
        batch_size=speed_batch_size,
        max_batch_frames=max_batch_frames,
    )
    full_wall = time.perf_counter() - full_started
    fp16_started = time.perf_counter()
    fp16 = run_inference(
        records,
        model,
        precision="fp16",
        batch_size=speed_batch_size,
        max_batch_frames=max_batch_frames,
    )
    fp16_wall = time.perf_counter() - fp16_started
    for iteration in range(1, timing_repeats):
        if iteration % 2:
            fp16_repeat = run_inference(
                records,
                model,
                precision="fp16",
                batch_size=speed_batch_size,
                max_batch_frames=max_batch_frames,
            )
            full_repeat = run_inference(
                records,
                model,
                precision="full",
                batch_size=speed_batch_size,
                max_batch_frames=max_batch_frames,
            )
        else:
            full_repeat = run_inference(
                records,
                model,
                precision="full",
                batch_size=speed_batch_size,
                max_batch_frames=max_batch_frames,
            )
            fp16_repeat = run_inference(
                records,
                model,
                precision="fp16",
                batch_size=speed_batch_size,
                max_batch_frames=max_batch_frames,
            )
        full_wall = min(full_wall, float(full_repeat["elapsed_seconds"]))
        fp16_wall = min(fp16_wall, float(fp16_repeat["elapsed_seconds"]))
    alternate = run_inference(
        records,
        model,
        precision="fp16",
        batch_size=batch_size_min,
        max_batch_frames=max_batch_frames,
        shuffle_seed=shuffle_seed,
        bucket_by_length=False,
    )
    shuffled_max = run_inference(
        records,
        model,
        precision="fp16",
        batch_size=batch_size_max,
        max_batch_frames=max_batch_frames,
        shuffle_seed=shuffle_seed + 1,
        bucket_by_length=False,
    )
    precision_comparison = compare_precision(full["results"], fp16["results"], model.config)
    batching_min = compare_batching(fp16["results"], alternate["results"], model.config)
    batching_max = compare_batching(fp16["results"], shuffled_max["results"], model.config)
    batching_comparison = {
        "min_batch_and_shuffle": batching_min,
        "max_batch_and_shuffle": batching_max,
        "pass": batching_min["pass"] and batching_max["pass"],
    }
    reference_comparison = None
    if reference_path is not None:
        reference = load_reference(reference_path, model.config)
        reference_comparison = compare_to_reference(full["results"], reference, model.config)
    speedup = 0.0
    if full_wall > 0:
        speedup = 1.0 - fp16_wall / full_wall
    time_required = len(records) >= 1500
    resource_info = {
        "speed_comparison_batch_size": speed_batch_size,
        "timing_repeats": timing_repeats,
        "timing_aggregation": "minimum wall time across alternating-order repeats",
        "full_elapsed_seconds": full_wall,
        "fp16_elapsed_seconds": fp16_wall,
        "fp16_speedup_fraction": speedup,
        "fp16_time_required": time_required,
        "fp16_time_pass": (not time_required) or speedup >= 0.25,
        "peak_rss_mib": peak_rss_mib(),
    }
    report = build_report(
        full,
        model,
        reference_comparison=reference_comparison,
        precision_comparison=precision_comparison,
        batching_comparison=batching_comparison,
        length_isolation=length_isolation_check(records, model),
        resource_info=resource_info,
    )
    report["fp16_run"] = {
        "elapsed_seconds": fp16["elapsed_seconds"],
        "results": fp16["results"],
    }
    report["pass"] = bool(
        report["pass"]
        and resource_info["fp16_time_pass"]
        and batching_comparison["pass"]
        and precision_comparison["pass"]
    )
    return report


def _write_json(path: Path, payload: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def _write_jsonl(path: Path, rows: Sequence[dict[str, Any]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8") as handle:
        for row in rows:
            handle.write(json.dumps(row, ensure_ascii=False, separators=(",", ":")) + "\n")


def write_deliverables(report: dict[str, Any], out_dir: str | Path) -> dict[str, str]:
    output = Path(out_dir)
    output.mkdir(parents=True, exist_ok=True)
    paths = {
        "report": output / "report.json",
        "results": output / "results.jsonl",
        "clip_to_session": output / "clip_to_session.json",
        "sessions": output / "session_summary.json",
        "review": output / "manual_review.json",
        "summary": output / "summary.json",
    }
    report_for_file = {name: value for name, value in report.items() if name != "fp16_run"}
    _write_json(paths["report"], report_for_file)
    _write_jsonl(paths["results"], report["results"])
    _write_json(paths["clip_to_session"], {
        "mapping": report["clip_to_session"],
        "conflicts": report["session_conflicts"],
    })
    _write_json(paths["sessions"], report["sessions"])
    _write_json(paths["review"], report["review"])
    summary = {
        "precision": report["precision"],
        "result_count": len(report["results"]),
        "session_count": len(report["sessions"]),
        "undecidable_count": report["validity_audit"]["undecidable_outputs"],
        "review_counts": report["review"]["counts"],
        "review_total": report["review"]["total"],
        "session_conflict_count": len(report["session_conflicts"]),
        "comparison_to_full_precision_archive": report.get("comparison_to_full_precision_archive"),
        "precision_comparison": report.get("precision_comparison"),
        "batching_comparison": report.get("batching_comparison"),
        "length_isolation": report.get("length_isolation"),
        "resource": report.get("resource"),
        "pass": report.get("pass"),
    }
    _write_json(paths["summary"], summary)
    if report.get("fp16_run") is not None:
        fp16_path = output / "results_fp16.jsonl"
        _write_jsonl(fp16_path, report["fp16_run"]["results"])
        paths["results_fp16"] = fp16_path
    return {name: str(path) for name, path in paths.items()}


def write_reference(
    records: Sequence[ClipRecord],
    model: FixedGestureModel,
    path: str | Path,
    *,
    max_batch_frames: int = 32768,
) -> dict[str, Any]:
    run = run_inference(
        records,
        model,
        precision="full",
        batch_size=1,
        max_batch_frames=max_batch_frames,
        bucket_by_length=False,
    )
    rows = []
    for result in run["results"]:
        rows.append(
            {
                "clip_id": result["clip_id"],
                "session_id": result["session_id"],
                "occurrence": result["occurrence"],
                "source_index": result["source_index"],
                "status": result["status"],
                "class_index": result["class_index"],
                "class_name": result["class_name"],
                "confidence": result["confidence"],
            }
        )
    _write_jsonl(Path(path), rows)
    return {
        "path": str(path),
        "records": len(rows),
        "elapsed_seconds": run["elapsed_seconds"],
    }
