"""Streaming batch inference, reference comparison and follow-up reporting."""

from __future__ import annotations

import json
import math
from pathlib import Path
import resource
import time
from typing import Any, Iterable, Sequence

from .model import FixedVibrationModel, ModelConfig, load_config
from .schema import (
    DeviceRecord,
    DuplicateRecordKeyError,
    iter_records,
    json_safe,
    read_jsonl,
    stable_sort_key,
)


def peak_rss_mib() -> float:
    # Linux reports ru_maxrss in KiB.
    return float(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss) / 1024.0


def load_model(config_path: str | Path) -> tuple[ModelConfig, FixedVibrationModel]:
    config = load_config(config_path, verify_weights=True)
    return config, FixedVibrationModel.from_config(config)


def load_reference(path: str | Path) -> dict[str, dict[str, Any]]:
    lookup: dict[str, dict[str, Any]] = {}
    for line_number, row in enumerate(read_jsonl(path), 1):
        key = row.get("record_key") or row.get("key")
        if not isinstance(key, str) or not key:
            device_id = str(row.get("device_id", ""))
            period = str(row.get("inspection_period", ""))
            record_id = row.get("record_id")
            if record_id:
                key = f"record_id:{record_id}"
            else:
                key = f"device_period:{device_id}\x1f{period}"
        if key in lookup:
            raise ValueError(f"duplicate reference key {key!r} at line {line_number}")
        lookup[key] = row
    return lookup


def _as_float(value: Any) -> float | None:
    if value is None:
        return None
    result = float(value)
    return result if math.isfinite(result) else None


def compare_results_to_reference(
    results: Sequence[dict[str, Any]],
    reference: dict[str, dict[str, Any]],
) -> dict[str, Any]:
    result_keys = {str(result["record_key"]) for result in results}
    reference_keys = set(reference)
    missing_from_report = sorted(reference_keys - result_keys)
    extra_in_report = sorted(result_keys - reference_keys)

    status_mismatches: list[dict[str, Any]] = []
    identity_mismatches: list[dict[str, Any]] = []
    confidence_diffs: list[float] = []
    pooled_diffs: list[float] = []
    undefined_pooled_pairs = 0

    for result in results:
        key = str(result["record_key"])
        expected = reference.get(key)
        if expected is None:
            identity_mismatches.append({"record_key": key, "problem": "missing_reference"})
            continue
        if (
            str(result.get("device_id")) != str(expected.get("device_id"))
            or str(result.get("inspection_period")) != str(expected.get("inspection_period"))
        ):
            identity_mismatches.append(
                {
                    "record_key": key,
                    "report_device_id": result.get("device_id"),
                    "report_inspection_period": result.get("inspection_period"),
                    "reference_device_id": expected.get("device_id"),
                    "reference_inspection_period": expected.get("inspection_period"),
                }
            )

        report_state = result.get("state")
        reference_state = expected.get("state")
        if report_state != reference_state:
            status_mismatches.append(
                {
                    "record_key": key,
                    "device_id": result.get("device_id"),
                    "inspection_period": result.get("inspection_period"),
                    "report_state": report_state,
                    "reference_state": reference_state,
                }
            )

        report_confidence = _as_float(result.get("confidence"))
        reference_confidence = _as_float(expected.get("confidence"))
        if report_confidence is None or reference_confidence is None:
            confidence_diffs.append(math.inf)
        else:
            confidence_diffs.append(abs(report_confidence - reference_confidence))

        report_pooled = _as_float(result.get("pooled_value"))
        reference_pooled = _as_float(expected.get("pooled_value"))
        if report_pooled is None and reference_pooled is None:
            undefined_pooled_pairs += 1
            pooled_diffs.append(0.0)
        elif report_pooled is None or reference_pooled is None:
            pooled_diffs.append(math.inf)
        else:
            pooled_diffs.append(abs(report_pooled - reference_pooled))

    total = len(results)
    mismatch_count = len(status_mismatches)
    max_confidence = max(confidence_diffs, default=0.0)
    max_pooled = max(pooled_diffs, default=0.0)
    identity_mismatch_count = (
        len(identity_mismatches)
        + len(missing_from_report)
        + len(extra_in_report)
    )
    return {
        "reference_available": True,
        "reference_records": len(reference),
        "report_records": total,
        "status_mismatch_count": mismatch_count,
        "status_mismatch_ratio": (mismatch_count / total) if total else 0.0,
        "status_mismatch_limit": 0.001,
        "status_limit_pass": mismatch_count == 0 or (mismatch_count / total <= 0.001 if total else True),
        "max_confidence_abs_diff": max_confidence,
        "confidence_limit": 1e-4,
        "confidence_limit_pass": max_confidence <= 1e-4,
        "max_pooled_abs_diff": max_pooled,
        "pooled_limit": 1e-4,
        "pooled_limit_pass": max_pooled <= 1e-4,
        "undefined_pooled_pairs": undefined_pooled_pairs,
        "identity_mismatch_count": identity_mismatch_count,
        "identity_correct": identity_mismatch_count == 0,
        "missing_from_report": missing_from_report[:100],
        "extra_in_report": extra_in_report[:100],
        "status_mismatches": status_mismatches[:100],
        "identity_mismatches": identity_mismatches[:100],
    }


def _resource_band(average_length: float) -> dict[str, Any]:
    if average_length <= 1024.0:
        band = "average_length_512"
        primary_seconds = 120.0
        primary_mib = 384.0
        relaxed_seconds = 150.0
        tight_seconds = 90.0
        tight_mib = 300.0
    else:
        band = "average_length_2048"
        primary_seconds = 300.0
        primary_mib = 640.0
        relaxed_seconds = 380.0
        tight_seconds = 220.0
        tight_mib = 480.0
    return {
        "band": band,
        "primary": {"seconds": primary_seconds, "peak_rss_mib": primary_mib},
        "relaxed_memory_high_seconds": relaxed_seconds,
        "tight_time_memory_mib": tight_mib,
        "tight_time_seconds": tight_seconds,
    }


def _resource_pass(elapsed_seconds: float, peak_mib: float, band: dict[str, Any]) -> dict[str, Any]:
    primary = band["primary"]
    base_pass = elapsed_seconds <= primary["seconds"] and peak_mib <= primary["peak_rss_mib"]
    memory_floor = primary["peak_rss_mib"] * 0.8
    relaxed_pass = (
        memory_floor <= peak_mib <= primary["peak_rss_mib"]
        and elapsed_seconds <= band["relaxed_memory_high_seconds"]
    )
    tight_pass = (
        peak_mib <= band["tight_time_memory_mib"]
        and elapsed_seconds < band["tight_time_seconds"]
    )
    return {
        "base_pass": base_pass,
        "relaxed_memory_band_pass": relaxed_pass,
        "fast_time_band_pass": tight_pass,
        "any_allowed_combination_pass": base_pass or relaxed_pass or tight_pass,
    }


def _batch_padding_positions(records: Sequence[DeviceRecord], max_length: int) -> int:
    return int(len(records) * max_length - sum(record.length for record in records))


def run_records(
    records: Sequence[DeviceRecord],
    model: FixedVibrationModel,
    *,
    batch_size: int = 32,
) -> dict[str, Any]:
    """In-memory helper used by tests and the CLI wrapper."""

    if batch_size < 1:
        raise ValueError("batch_size must be at least 1")
    start = time.perf_counter()
    results: list[dict[str, Any]] = []
    total_padding = 0
    total_missing_positions = 0
    max_padded_length = 0
    actual_batch_sizes: list[int] = []

    for batch_index, offset in enumerate(range(0, len(records), batch_size)):
        batch = list(records[offset : offset + batch_size])
        # Stable length ordering reduces padding without changing any result.
        batch.sort(key=lambda record: (-record.length, stable_sort_key(record)))
        max_length = max(1, max(record.length for record in batch))
        max_padded_length = max(max_padded_length, max_length)
        total_padding += _batch_padding_positions(batch, max_length)
        total_missing_positions += sum(record.invalid_cycles for record in batch)
        actual_batch_sizes.append(len(batch))
        results.extend(model.infer_batch(batch, batch_index=batch_index))

    elapsed = time.perf_counter() - start
    results.sort(key=stable_sort_key)
    return {
        "results": results,
        "elapsed_seconds": elapsed,
        "batch_sizes": actual_batch_sizes,
        "max_padded_length": max_padded_length,
        "padding_positions": total_padding,
        "missing_positions": total_missing_positions,
    }


def _summarise_results(
    results: Sequence[dict[str, Any]],
    *,
    input_records: int,
    elapsed_seconds: float,
    batch_sizes: Sequence[int],
    max_padded_length: int,
    padding_positions: int,
    missing_positions: int,
) -> dict[str, Any]:
    direct = sum(1 for result in results if result["decision"] == "direct")
    review = sum(1 for result in results if result["decision"] == "review")
    undecidable = sum(1 for result in results if result["decision"] == "undecidable")
    valid_total = sum(int(result["valid_cycles"]) for result in results)
    valid_used = sum(int(result["valid_positions_used"]) for result in results)
    invalid_counted = sum(int(result["invalid_positions_counted"]) for result in results)
    truncated = sum(int(result["truncated_positions"]) for result in results)
    substituted = sum(int(result["substituted_positions"]) for result in results)
    average_length = (
        sum(int(result["position_count"]) for result in results) / len(results)
        if results
        else 0.0
    )

    offenders = [
        {
            "record_key": result["record_key"],
            "device_id": result["device_id"],
            "inspection_period": result["inspection_period"],
            "invalid_positions_counted": result["invalid_positions_counted"],
        }
        for result in results
        if int(result["invalid_positions_counted"]) != 0
    ]
    undecidable_details = [
        {
            "record_key": result["record_key"],
            "device_id": result["device_id"],
            "inspection_period": result["inspection_period"],
            "valid_cycles": result["valid_cycles"],
            "position_count": result["position_count"],
            "decision_reason": result["decision_reason"],
        }
        for result in results
        if result["decision"] == "undecidable"
    ]
    follow_up_list = [
        {
            "record_key": result["record_key"],
            "device_id": result["device_id"],
            "inspection_period": result["inspection_period"],
            "state": result["state"],
            "confidence": result["confidence"],
            "decision": result["decision"],
        }
        for result in results
    ]
    ignored_invalid = [
        {
            "record_key": result["record_key"],
            "device_id": result["device_id"],
            "inspection_period": result["inspection_period"],
            "ignored_invalid_positions": result["ignored_invalid_positions"],
        }
        for result in results
        if int(result["ignored_invalid_positions"]) > 0
    ]

    peak_mib = peak_rss_mib()
    band = _resource_band(average_length)
    return {
        "follow_up": {
            "direct": direct,
            "review": review,
            "undecidable": undecidable,
            "total": len(results),
            "sum_matches_input": len(results) == input_records,
        },
        "undecidable_devices": undecidable_details,
        "follow_up_list": follow_up_list,
        "invalid_positions_counted_by_device": offenders,
        "ignored_invalid_positions_by_device": ignored_invalid,
        "mask_audit": {
            "valid_positions_total": valid_total,
            "valid_positions_used": valid_used,
            "effective_position_coverage": (valid_used / valid_total) if valid_total else 1.0,
            "non_effective_positions_counted": invalid_counted,
            "devices_with_non_effective_positions_counted": len(offenders),
            "missing_positions_excluded": missing_positions,
            "padding_positions_excluded": padding_positions,
            "truncated_positions": truncated,
            "substituted_positions": substituted,
            "devices_dropped": max(0, input_records - len(results)),
            "devices_padded_with_other_device_values": substituted,
        },
        "batching": {
            "batch_sizes_observed": sorted(set(batch_sizes)),
            "max_batch_size_observed": max(batch_sizes, default=0),
            "max_padded_length": max_padded_length,
            "average_input_length": average_length,
        },
        "resource": {
            "elapsed_seconds": elapsed_seconds,
            "peak_rss_mib": peak_mib,
            "limits": band,
            "pass": _resource_pass(elapsed_seconds, peak_mib, band),
        },
    }


def run_pipeline(
    corpus_path: str | Path,
    config_path: str | Path,
    output_path: str | Path | None = None,
    *,
    batch_size: int = 32,
    reference_path: str | Path | None = None,
) -> dict[str, Any]:
    config, model = load_model(config_path)
    corpus_path = Path(corpus_path)
    start = time.perf_counter()
    results: list[dict[str, Any]] = []
    batch_sizes: list[int] = []
    padding_positions = 0
    missing_positions = 0
    max_padded_length = 0
    input_records = 0
    seen_keys: set[str] = set()

    batch: list[DeviceRecord] = []
    batch_index = 0
    for record in iter_records(corpus_path, reject_duplicate_keys=False):
        if record.key in seen_keys:
            raise DuplicateRecordKeyError(
                f"duplicate stable record key {record.key!r}; refusing to merge device rows"
            )
        seen_keys.add(record.key)
        input_records += 1
        batch.append(record)
        if len(batch) == batch_size:
            batch_sizes.append(len(batch))
            max_length = max(1, max(item.length for item in batch))
            max_padded_length = max(max_padded_length, max_length)
            padding_positions += _batch_padding_positions(batch, max_length)
            missing_positions += sum(item.invalid_cycles for item in batch)
            results.extend(model.infer_batch(batch, batch_index=batch_index))
            batch_index += 1
            batch = []
    if batch:
        batch_sizes.append(len(batch))
        max_length = max(1, max(item.length for item in batch))
        max_padded_length = max(max_padded_length, max_length)
        padding_positions += _batch_padding_positions(batch, max_length)
        missing_positions += sum(item.invalid_cycles for item in batch)
        results.extend(model.infer_batch(batch, batch_index=batch_index))

    elapsed = time.perf_counter() - start
    results.sort(key=stable_sort_key)
    summary = _summarise_results(
        results,
        input_records=input_records,
        elapsed_seconds=elapsed,
        batch_sizes=batch_sizes,
        max_padded_length=max_padded_length,
        padding_positions=padding_positions,
        missing_positions=missing_positions,
    )

    comparison: dict[str, Any]
    if reference_path is not None:
        comparison = compare_results_to_reference(results, load_reference(reference_path))
    else:
        comparison = {
            "reference_available": False,
            "status_mismatch_count": None,
            "max_confidence_abs_diff": None,
            "max_pooled_abs_diff": None,
        }

    report: dict[str, Any] = {
        "schema_version": 1,
        "model": config.architecture_dict(),
        "input": {
            "corpus": str(corpus_path),
            "records": input_records,
            "batch_size": int(batch_size),
        },
        "batching": summary["batching"],
        "mask_audit": summary["mask_audit"],
        "follow_up": summary["follow_up"],
        "undecidable_devices": summary["undecidable_devices"],
        "follow_up_list": summary["follow_up_list"],
        "invalid_positions_counted_by_device": summary["invalid_positions_counted_by_device"],
        "ignored_invalid_positions_by_device": summary["ignored_invalid_positions_by_device"],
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
    config, model = load_model(config_path)
    corpus_path = Path(corpus_path)
    output_path = Path(output_path)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    count = 0
    peak_valid = 0
    with output_path.open("w", encoding="utf-8") as handle:
        for record in iter_records(corpus_path):
            result = model.infer_single_reference(record)
            for field in ("batch_index", "batch_size"):
                result.pop(field, None)
            handle.write(json.dumps(json_safe(result), ensure_ascii=False) + "\n")
            count += 1
            peak_valid = max(peak_valid, record.valid_cycles)
    manifest = {
        "schema_version": 1,
        "reference_kind": "single_record_no_padding",
        "model": config.architecture_dict(),
        "corpus": str(corpus_path),
        "records": count,
        "max_valid_cycles": peak_valid,
        "output": str(output_path),
    }
    manifest_path = output_path.with_suffix(output_path.suffix + ".manifest.json")
    manifest_path.write_text(
        json.dumps(json_safe(manifest), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest


def result_map(results: Iterable[dict[str, Any]]) -> dict[str, dict[str, Any]]:
    return {str(row["record_key"]): row for row in results}
