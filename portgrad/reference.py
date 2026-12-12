"""Independent one-window-at-a-time reference ledger.

This module intentionally does not call the batched reduction kernel.  It
walks windows in arrival order, performs the canonical per-window float64
math, and merges the resulting coefficient vectors in Python/NumPy.
"""

from __future__ import annotations

import csv
from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional

import numpy as np

from .engine import _availability_rows, _cable_rows, _duplicate_rows, _group_rows
from .engine import _index_rows, _rejection_row, _window_row, _write_csv
from .io import BatchData, BatchSpec, discover_batches, load_batch
from .model import FrozenModel, infer_one_window, load_model
from .schema import (
    AVAILABILITY_FIELDS,
    CABLE_SUMMARY_FIELDS,
    DISPOSITION_DUPLICATE,
    DISPOSITION_FIRST,
    DUPLICATE_FIELDS,
    REJECTION_FIELDS,
    STATUS_EMPTY,
    STATUS_NORMAL,
    STATUS_REJECTED,
    STATUS_SINGLE,
    WINDOW_FIELDS,
    REASON_BAD_LABEL,
    REASON_BAD_OFFSETS,
    REASON_EMPTY,
    REASON_LENGTH_ZERO,
    REASON_MISSING_CABLE,
    REASON_NONFINITE,
    REASON_SINGLE,
)


@dataclass
class RefWindow:
    record_id: int
    batch_id: str
    arrival_index: int
    window_id: int
    cable_id: int
    label: int
    start: int
    end: int
    window_length: int
    n_valid: int
    observation_status: str
    reason_category: str = ""
    dedup_disposition: str = DISPOSITION_FIRST
    counted_in_ledger: int = 0
    occurrence_rank: int = 1
    owner: Optional["RefWindow"] = None
    state: Optional[int] = None
    confidence: Optional[float] = None

    @property
    def key(self) -> int:
        return self.window_id

    @property
    def owner_record_id(self) -> int:
        return self.record_id if self.owner is None else self.owner.record_id

    @property
    def owner_batch_id(self) -> str:
        return self.batch_id if self.owner is None else self.owner.batch_id


@dataclass
class RefBatch:
    spec: str
    windows: list[RefWindow]
    counts: dict[int, dict[str, int]]
    group_hits: dict[tuple[int, int], int]
    group_coefficients: dict[tuple[int, int], np.ndarray]
    actual_cables: set[int]


@dataclass
class RefLedger:
    owners: dict[int, RefWindow] = field(default_factory=dict)
    occurrence_count: dict[int, int] = field(default_factory=dict)
    meta_by_batch: dict[str, list[RefWindow]] = field(default_factory=dict)


def _empty_counts() -> dict[str, int]:
    return {
        "window_count": 0,
        "valid_window_count": 0,
        "valid_observation_count": 0,
        "hit_count": 0,
        "empty_mask_count": 0,
        "single_sample_count": 0,
        "rejected_window_count": 0,
        "duplicate_window_count": 0,
    }


def _derive_window(data: BatchData, index: int,
                   model: FrozenModel) -> RefWindow:
    start = int(data.offsets[index])
    end = int(data.offsets[index + 1])
    cable_id = int(data.cable_ids[index])
    label = int(data.labels[index])
    reasons = []
    if start < 0 or end < start or end > data.tensions.size:
        start = end = 0
        reasons.append(REASON_BAD_OFFSETS)
    length = end - start
    if length == 0:
        reasons.append(REASON_LENGTH_ZERO)
    if cable_id < 0:
        reasons.append(REASON_MISSING_CABLE)
    if length:
        if not np.all(np.isfinite(data.tensions[start:end])):
            reasons.append(REASON_NONFINITE)
        idx = data.embedding_indices[start:end]
        if np.any((idx < 0) | (idx >= model.vocab_size)):
            reasons.append("EMBEDDING_INDEX_OUT_OF_RANGE")
    if label < 0 or label >= model.state_count:
        reasons.append(REASON_BAD_LABEL)
    n_valid = int(np.count_nonzero(data.mask[start:end]))
    if reasons:
        status = STATUS_REJECTED
        reason = "|".join(dict.fromkeys(reasons))
    elif n_valid == 0:
        status = STATUS_EMPTY
        reason = REASON_EMPTY
    elif n_valid == 1:
        status = STATUS_SINGLE
        reason = REASON_SINGLE
    else:
        status = STATUS_NORMAL
        reason = ""
    return RefWindow(
        record_id=int(data.record_ids[index]),
        batch_id=data.batch_id,
        arrival_index=index,
        window_id=int(data.window_ids[index]),
        cable_id=cable_id,
        label=label,
        start=start,
        end=end,
        window_length=length,
        n_valid=n_valid,
        observation_status=status,
        reason_category=reason,
    )


def _count_batch(windows: list[RefWindow]) -> dict[int, dict[str, int]]:
    counts = {}
    for window in windows:
        if window.cable_id < 0:
            continue
        bucket = counts.setdefault(window.cable_id, _empty_counts())
        bucket["window_count"] += 1
        if window.observation_status == STATUS_NORMAL:
            if window.counted_in_ledger:
                bucket["valid_window_count"] += 1
                bucket["valid_observation_count"] += window.n_valid
                bucket["hit_count"] += window.n_valid
        elif window.observation_status == STATUS_EMPTY:
            bucket["empty_mask_count"] += 1
        elif window.observation_status == STATUS_SINGLE:
            bucket["single_sample_count"] += 1
        elif window.observation_status == STATUS_REJECTED:
            bucket["rejected_window_count"] += 1
        if window.dedup_disposition == DISPOSITION_DUPLICATE:
            bucket["duplicate_window_count"] += 1
    return counts


def _reference_batch(data: BatchData, model: FrozenModel,
                     ledger: RefLedger) -> RefBatch:
    windows = []
    actual_cables = set()
    for index in range(data.window_count):
        window = _derive_window(data, index, model)
        owner = ledger.owners.get(window.key)
        ledger.occurrence_count[window.key] = ledger.occurrence_count.get(
            window.key, 0) + 1
        window.occurrence_rank = ledger.occurrence_count[window.key]
        if owner is None:
            ledger.owners[window.key] = window
            window.owner = window
            window.dedup_disposition = DISPOSITION_FIRST
            window.counted_in_ledger = int(window.observation_status == STATUS_NORMAL)
        else:
            window.owner = owner
            window.dedup_disposition = DISPOSITION_DUPLICATE
            window.counted_in_ledger = 0
        if window.cable_id >= 0:
            actual_cables.add(window.cable_id)
        windows.append(window)

    group_coefficients: dict[tuple[int, int], np.ndarray] = {}
    group_hits: dict[tuple[int, int], int] = {}
    for window in windows:
        if not (window.dedup_disposition == DISPOSITION_FIRST
                and window.observation_status == STATUS_NORMAL):
            continue
        indices = data.embedding_indices[window.start:window.end]
        tensions = data.tensions[window.start:window.end]
        mask = data.mask[window.start:window.end]
        valid_idx = indices[mask]
        valid_values = tensions[mask]
        n_valid = int(mask.sum())
        state, confidence, diff = infer_one_window(
            model, indices, tensions, mask, window.label)
        window.state = state
        window.confidence = confidence

        point_coefficients = (np.tanh(valid_values) / n_valid)[:, None] * diff[None, :]
        unique_indices, inverse, counts = np.unique(
            valid_idx, return_inverse=True, return_counts=True)
        per_index = np.zeros((unique_indices.size, model.state_count),
                             dtype=np.float64)
        np.add.at(per_index, inverse, point_coefficients)
        for position, embedding_index in enumerate(unique_indices):
            key = (window.cable_id, int(embedding_index))
            if key in group_coefficients:
                group_coefficients[key] += per_index[position]
            else:
                group_coefficients[key] = per_index[position].copy()
            group_hits[key] = group_hits.get(key, 0) + int(counts[position])

    for window in windows:
        if window.owner is not None and window.owner is not window:
            window.state = window.owner.state
            window.confidence = window.owner.confidence
    counts = _count_batch(windows)
    return RefBatch(data.batch_id, windows, counts, group_hits,
                    group_coefficients, actual_cables)


def _add_counts(target: dict[str, int], source: dict[str, int]) -> None:
    for name, value in source.items():
        target[name] = target.get(name, 0) + int(value)


def build_reference(profile_path: str | Path, model_path: str | Path,
                    out_dir: str | Path | None = None) -> Path:
    profile = Path(profile_path)
    destination = Path(out_dir) if out_dir else profile / "reference"
    destination.mkdir(parents=True, exist_ok=True)
    model = load_model(model_path)
    ledger = RefLedger()
    batch_results = []
    global_counts: dict[int, dict[str, int]] = {}
    global_group_coefficients: dict[tuple[int, int], np.ndarray] = {}
    global_group_hits: dict[tuple[int, int], int] = {}

    for spec in discover_batches(profile_path):
        data = load_batch(spec)
        result = _reference_batch(data, model, ledger)
        ledger.meta_by_batch[spec.batch_id] = result.windows
        batch_results.append(result)
        for cable, bucket in result.counts.items():
            _add_counts(global_counts.setdefault(cable, _empty_counts()), bucket)
        for key, value in result.group_hits.items():
            global_group_hits[key] = global_group_hits.get(key, 0) + value
        for key, coefficients in result.group_coefficients.items():
            if key in global_group_coefficients:
                global_group_coefficients[key] += coefficients
            else:
                global_group_coefficients[key] = coefficients.copy()

    # Batches and the global one-shot merge use the same output schemas.
    global_index_hits = np.zeros(model.vocab_size, dtype=np.int64)
    global_index_state = np.zeros((model.vocab_size, model.state_count),
                                  dtype=np.float64)
    for result in batch_results:
        index_hits = np.zeros(model.vocab_size, dtype=np.int64)
        index_state = np.zeros((model.vocab_size, model.state_count),
                               dtype=np.float64)
        for (_, index), coefficients in result.group_coefficients.items():
            index_hits[index] += result.group_hits[(_, index)]
            index_state[index] += coefficients
        global_index_hits += index_hits
        global_index_state += index_state
        batch_dir = destination / "batches" / _safe_ref_name(result.spec)
        _write_csv(batch_dir / "index_summary.csv",
                   _index_fields(model), _index_rows(
                       result.spec, model, index_hits, index_state))
        _write_csv(batch_dir / "cable_index_contributions.csv",
                   _cable_index_fields(model), _group_rows(
                       result.spec, model, result.group_hits,
                       result.group_coefficients))
        _write_csv(batch_dir / "cable_summary.csv", CABLE_SUMMARY_FIELDS,
                   _cable_rows(result.spec, model.projection,
                               result.counts, result.group_hits,
                               result.group_coefficients))
        _write_csv(batch_dir / "availability.csv", AVAILABILITY_FIELDS,
                   _availability_rows("batch", result.spec,
                                      result.counts, result.group_hits))
        _write_csv(batch_dir / "window_reference.csv", WINDOW_FIELDS,
                   [_window_row_ref(window) for window in result.windows])
        _write_csv(batch_dir / "rejections.csv", REJECTION_FIELDS,
                   [_rejection_row_ref(window) for window in result.windows
                    if window.observation_status == STATUS_REJECTED])

    _write_csv(destination / "index_reference.csv", _index_fields(model),
               _index_rows("__global__", model, global_index_hits,
                           global_index_state))
    _write_csv(destination / "cable_index_reference.csv",
               _cable_index_fields(model), _group_rows(
                   "__global__", model, global_group_hits,
                   global_group_coefficients))
    _write_csv(destination / "cable_reference.csv", CABLE_SUMMARY_FIELDS,
               _cable_rows("__global__", model.projection, global_counts,
                           global_group_hits, global_group_coefficients))
    _write_csv(destination / "availability_reference.csv", AVAILABILITY_FIELDS,
               _availability_rows("global", "__global__", global_counts,
                                  global_group_hits))
    all_windows = [window for result in batch_results for window in result.windows]
    _write_csv(destination / "window_reference.csv", WINDOW_FIELDS,
               [_window_row_ref(window) for window in all_windows])
    _write_csv(destination / "rejections.csv", REJECTION_FIELDS,
               [_rejection_row_ref(window) for window in all_windows
                if window.observation_status == STATUS_REJECTED])
    _write_csv(destination / "duplicate_reference.csv", DUPLICATE_FIELDS,
               _duplicate_rows_ref(ledger))
    _write_csv(destination / "batch_cable_sets.csv",
               ("batch_id", "cable_id"),
               ({"batch_id": result.spec, "cable_id": cable}
                for result in batch_results
                for cable in sorted(result.actual_cables)))
    return destination


def _safe_ref_name(name: str) -> str:
    import re
    return re.sub(r"[^A-Za-z0-9_.-]+", "_", name) or "batch"


def _index_fields(model: FrozenModel):
    from .schema import index_fields
    return index_fields(model.embedding_dim)


def _cable_index_fields(model: FrozenModel):
    from .schema import cable_index_fields
    return cable_index_fields(model.embedding_dim, model.state_count)


def _window_row_ref(window: RefWindow) -> dict:
    owner = window.owner or window
    state = window.state if window.state is not None else owner.state
    confidence = (window.confidence if window.confidence is not None
                  else owner.confidence)
    return {
        "record_id": window.record_id,
        "batch_id": window.batch_id,
        "arrival_index": window.arrival_index,
        "window_id": window.window_id,
        "cable_id": "" if window.cable_id < 0 else window.cable_id,
        "observation_status": window.observation_status,
        "dedup_disposition": window.dedup_disposition,
        "counted_in_ledger": window.counted_in_ledger,
        "owner_record_id": window.owner_record_id,
        "owner_batch_id": window.owner_batch_id,
        "state": "" if state is None else state,
        "confidence": "" if confidence is None else confidence,
        "n_valid": window.n_valid,
        "window_length": window.window_length,
        "reason_category": window.reason_category,
    }


def _rejection_row_ref(window: RefWindow) -> dict:
    return {
        "batch_id": window.batch_id,
        "record_id": window.record_id,
        "arrival_index": window.arrival_index,
        "window_id": window.window_id,
        "cable_id": "" if window.cable_id < 0 else window.cable_id,
        "window_length": window.window_length,
        "n_valid": window.n_valid,
        "reason_category": window.reason_category,
    }


def _duplicate_rows_ref(ledger: RefLedger):
    from .schema import (
        DUPLICATE_FIRST_COUNTED,
        DUPLICATE_FIRST_NOT_COUNTED,
        DUPLICATE_SUPPRESSED,
    )
    rows = []
    for windows in ledger.meta_by_batch.values():
        for window in windows:
            if ledger.occurrence_count.get(window.key, 0) <= 1:
                continue
            if window.occurrence_rank == 1:
                disposition = (DUPLICATE_FIRST_COUNTED
                               if window.counted_in_ledger
                               else DUPLICATE_FIRST_NOT_COUNTED)
            else:
                disposition = DUPLICATE_SUPPRESSED
            rows.append({
                "batch_id": window.batch_id,
                "record_id": window.record_id,
                "arrival_index": window.arrival_index,
                "window_id": window.window_id,
                "cable_id": "" if window.cable_id < 0 else window.cable_id,
                "occurrence_rank": window.occurrence_rank,
                "disposition": disposition,
                "counted_in_ledger": window.counted_in_ledger,
                "observation_status": window.observation_status,
                "owner_batch_id": window.owner_batch_id,
                "owner_record_id": window.owner_record_id,
            })
    return rows
