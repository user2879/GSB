"""Batched tensor-gradient ledger with first-owner deduplication."""

from __future__ import annotations

import csv
import json
import os
import re
import resource
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional

import numpy as np

from .io import BatchData, BatchSpec, discover_batches, load_batch
from .model import FrozenModel, load_model, softmax
from .schema import (
    AVAILABILITY_FIELDS,
    CABLE_SUMMARY_FIELDS,
    DISPOSITION_DUPLICATE,
    DISPOSITION_FIRST,
    DUPLICATE_FIELDS,
    DUPLICATE_FIRST_COUNTED,
    DUPLICATE_FIRST_NOT_COUNTED,
    DUPLICATE_SUPPRESSED,
    REASON_BAD_LABEL,
    REASON_BAD_OFFSETS,
    REASON_EMPTY,
    REASON_LENGTH_ZERO,
    REASON_MISSING_CABLE,
    REASON_NONFINITE,
    REASON_SINGLE,
    REJECTION_FIELDS,
    STATUS_EMPTY,
    STATUS_NORMAL,
    STATUS_REJECTED,
    STATUS_SINGLE,
    WINDOW_FIELDS,
    availability_decision,
    cable_index_fields,
    contribution_l1,
    contribution_l2,
    csv_value,
    index_fields,
)

REASON_INDEX_RANGE = "EMBEDDING_INDEX_OUT_OF_RANGE"


@dataclass
class WindowMeta:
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
    owner: Optional["WindowMeta"] = None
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
class BatchResult:
    spec: BatchSpec
    metas: list[WindowMeta]
    actual_cables: set[int]
    counts: dict[int, dict[str, int]]
    index_hits: np.ndarray
    index_state_sums: np.ndarray
    group_hits: dict[tuple[int, int], int]
    group_state_sums: dict[tuple[int, int], np.ndarray]


@dataclass
class GlobalLedger:
    meta_by_batch: dict[str, list[WindowMeta]] = field(default_factory=dict)
    batch_results: list[BatchResult] = field(default_factory=list)
    cable_counts: dict[int, dict[str, int]] = field(default_factory=dict)
    index_hits: np.ndarray | None = None
    index_state_sums: np.ndarray | None = None
    group_hits: dict[tuple[int, int], int] = field(default_factory=dict)
    group_state_sums: dict[tuple[int, int], np.ndarray] = field(default_factory=dict)
    occurrence_count: dict[int, int] = field(default_factory=dict)
    owners: dict[int, WindowMeta] = field(default_factory=dict)


def _new_cable_counts() -> dict[str, int]:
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


def _add_counts(target: dict[str, int], source: dict[str, int]) -> None:
    for key, value in source.items():
        target[key] = target.get(key, 0) + int(value)


def _safe_name(batch_id: str) -> str:
    return re.sub(r"[^A-Za-z0-9_.-]+", "_", batch_id) or "batch"


def _window_meta(data: BatchData, index: int,
                 model: FrozenModel) -> WindowMeta:
    start = int(data.offsets[index])
    end = int(data.offsets[index + 1])
    cable_id = int(data.cable_ids[index])
    label = int(data.labels[index])
    reasons: list[str] = []
    if start < 0 or end < start or end > data.tensions.size:
        start = end = 0
        reasons.append(REASON_BAD_OFFSETS)
    length = end - start
    if length == 0:
        reasons.append(REASON_LENGTH_ZERO)
    if cable_id < 0:
        reasons.append(REASON_MISSING_CABLE)
    if length:
        values = data.tensions[start:end]
        if not np.isfinite(values).all():
            reasons.append(REASON_NONFINITE)
        indices = data.embedding_indices[start:end]
        if ((indices < 0) | (indices >= model.vocab_size)).any():
            reasons.append(REASON_INDEX_RANGE)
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
    return WindowMeta(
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


def _infer_normal_block(data: BatchData,
                        selected: list[WindowMeta],
                        local_cable: dict[int, int],
                        local_cables: list[int],
                        model: FrozenModel,
                        group_state: np.ndarray,
                        group_hits: np.ndarray) -> None:
    if not selected:
        return
    parts_t = [data.tensions[m.start:m.end] for m in selected]
    parts_i = [data.embedding_indices[m.start:m.end] for m in selected]
    parts_m = [data.mask[m.start:m.end] for m in selected]
    tensions = np.concatenate(parts_t)
    indices = np.concatenate(parts_i)
    masks = np.concatenate(parts_m).astype(bool, copy=False)
    lengths = np.asarray([m.window_length for m in selected], dtype=np.int64)
    point_window = np.repeat(np.arange(len(selected), dtype=np.int64), lengths)
    n_valid = np.bincount(point_window[masks], minlength=len(selected))
    if (n_valid < 2).any():
        raise RuntimeError("normal-window block unexpectedly lost valid points")

    tanh_values = np.tanh(tensions)
    weighted = np.where(masks, tanh_values, 0.0)
    local_rows = model.embedding[indices] * weighted[:, None]
    starts = np.cumsum(lengths) - lengths
    pooled_numerator = np.add.reduceat(local_rows, starts, axis=0)
    pooled = pooled_numerator / n_valid[:, None]
    logits = pooled @ model.projection + model.bias
    probs = softmax(logits)
    state = np.argmax(probs, axis=1)
    confidence = probs[np.arange(len(selected)), state]

    labels = np.asarray([m.label for m in selected], dtype=np.int64)
    diff = probs
    diff[np.arange(len(selected)), labels] -= 1.0

    for local_index, meta in enumerate(selected):
        meta.state = int(state[local_index])
        meta.confidence = float(confidence[local_index])

    valid_positions = np.flatnonzero(masks)
    point_window_valid = point_window[valid_positions]
    index_valid = indices[valid_positions]
    cable_per_window = np.asarray([m.cable_id for m in selected],
                                  dtype=np.int64)
    cable_valid = cable_per_window[point_window_valid]
    local_valid = np.fromiter(
        (local_cable[int(c)] for c in cable_valid), dtype=np.int64,
        count=cable_valid.size)
    flat_key = local_valid * model.vocab_size + index_valid
    scale = tanh_values[valid_positions] / n_valid[point_window_valid]
    coefficients = scale[:, None] * diff[point_window_valid]
    group_length = len(local_cables) * model.vocab_size
    for state_index in range(model.state_count):
        group_state[:, state_index] += np.bincount(
            flat_key, weights=coefficients[:, state_index],
            minlength=group_length)
    group_hits += np.bincount(flat_key, minlength=group_length)


def _count_cable_occurrences(metas: list[WindowMeta],
                             actual_cables: set[int]) -> dict[int, dict[str, int]]:
    counts = {cable: _new_cable_counts() for cable in actual_cables}
    for meta in metas:
        if meta.cable_id < 0:
            continue
        bucket = counts.setdefault(meta.cable_id, _new_cable_counts())
        bucket["window_count"] += 1
        if meta.observation_status == STATUS_NORMAL:
            if meta.counted_in_ledger:
                bucket["valid_window_count"] += 1
                bucket["valid_observation_count"] += meta.n_valid
                bucket["hit_count"] += meta.n_valid
        elif meta.observation_status == STATUS_EMPTY:
            bucket["empty_mask_count"] += 1
        elif meta.observation_status == STATUS_SINGLE:
            bucket["single_sample_count"] += 1
        elif meta.observation_status == STATUS_REJECTED:
            bucket["rejected_window_count"] += 1
        if meta.dedup_disposition == DISPOSITION_DUPLICATE:
            bucket["duplicate_window_count"] += 1
    return counts


def _write_csv(path: Path, fields, rows) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", newline="") as fh:
        writer = csv.writer(fh, lineterminator="\n")
        writer.writerow(fields)
        for row in rows:
            if isinstance(row, dict):
                values = [row.get(name) for name in fields]
            else:
                values = row
            writer.writerow([
                "" if value is None else
                ("0" if value == 0.0 else format(value, ".17g"))
                if type(value) is float else value
                for value in values
            ])


def _remove_legacy_batch_outputs(directory: Path) -> None:
    """Remove per-batch files emitted by earlier output layouts."""
    for name in ("cable_index_contributions.csv", "window_results.csv",
                 "rejections.csv", "duplicate_ledger.csv"):
        candidate = directory / name
        if candidate.exists():
            candidate.unlink()


def _index_rows(batch_id: str, model: FrozenModel, hits: np.ndarray,
                state_sums: np.ndarray):
    contributions = state_sums @ model.projection.T
    rows = []
    for index in np.flatnonzero(hits):
        vector = contributions[index]
        absolute = float(np.abs(vector).sum())
        squared = float(np.dot(vector, vector) ** 0.5)
        rows.append((batch_id, int(index), int(hits[index]),
                     *map(float, vector.tolist()), absolute, squared))
    return rows


def _group_rows(batch_id: str, model: FrozenModel,
                group_hits: dict[tuple[int, int], int],
                group_state_sums: dict[tuple[int, int], np.ndarray]):
    keys = sorted(group_state_sums)
    if not keys:
        return []
    state_matrix = np.vstack([group_state_sums[key] for key in keys])
    vectors = state_matrix @ model.projection.T
    rows = []
    for position, key in enumerate(keys):
        cable_id, index = key
        rows.append((batch_id, cable_id, index, int(group_hits[key]),
                     *map(float, state_matrix[position].tolist()),
                     *map(float, vectors[position].tolist())))
    return rows


def _cable_rows(batch_id: str, projection: np.ndarray,
                counts: dict[int, dict[str, int]],
                group_hits: dict[tuple[int, int], int],
                group_state_sums: dict[tuple[int, int], np.ndarray]):
    by_cable: dict[int, list[tuple[int, np.ndarray]]] = {}
    keys = sorted(group_state_sums)
    if keys:
        state_matrix = np.vstack([group_state_sums[key] for key in keys])
        vectors = state_matrix @ projection.T
        for key, vector in zip(keys, vectors):
            by_cable.setdefault(key[0], []).append((key[1], vector))
    rows = []
    for cable_id in sorted(counts):
        bucket = counts[cable_id]
        entries = by_cable.get(cable_id, [])
        indices_text = "|".join(str(index) for index, _ in entries)
        contributions_text = "|".join(
            str(index) + ":" + ",".join(format(float(value), ".8g")
                                        for value in vector.tolist())
            for index, vector in entries)
        squared = 0.0
        absolute = 0.0
        for _, vector in entries:
            absolute += float(np.abs(vector).sum())
            squared += float(np.dot(vector, vector))
        rows.append((
            batch_id,
            cable_id,
            bucket["window_count"],
            bucket["valid_window_count"],
            bucket["valid_observation_count"],
            bucket["hit_count"],
            bucket["empty_mask_count"],
            bucket["single_sample_count"],
            bucket["rejected_window_count"],
            bucket["duplicate_window_count"],
            len(entries),
            indices_text,
            contributions_text,
            absolute,
            squared ** 0.5,
        ))
    return rows


def _availability_rows(scope: str, batch_id: str,
                       counts: dict[int, dict[str, int]],
                       group_hits: dict[tuple[int, int], int]):
    index_sets: dict[int, set[int]] = {cable: set() for cable in counts}
    for cable_id, index in group_hits:
        index_sets.setdefault(cable_id, set()).add(index)
    rows = []
    for cable_id in sorted(counts):
        bucket = counts[cable_id]
        usable, reason = availability_decision(
            int(bucket["valid_window_count"]),
            int(bucket["valid_observation_count"]),
            len(index_sets.get(cable_id, ())))
        rows.append((
            scope,
            batch_id,
            cable_id,
            int(bucket["window_count"]),
            int(bucket["valid_window_count"]),
            int(bucket["valid_observation_count"]),
            len(index_sets.get(cable_id, ())),
            usable,
            reason,
        ))
    return rows


def _window_row(meta: WindowMeta) -> tuple:
    owner = meta.owner or meta
    state = meta.state if meta.state is not None else owner.state
    confidence = (meta.confidence if meta.confidence is not None
                  else owner.confidence)
    return (
        meta.record_id,
        meta.batch_id,
        meta.arrival_index,
        meta.window_id,
        "" if meta.cable_id < 0 else meta.cable_id,
        meta.observation_status,
        meta.dedup_disposition,
        meta.counted_in_ledger,
        meta.owner_record_id,
        meta.owner_batch_id,
        "" if state is None else state,
        "" if confidence is None else confidence,
        meta.n_valid,
        meta.window_length,
        meta.reason_category,
    )


def _rejection_row(meta: WindowMeta) -> tuple:
    return (
        meta.batch_id,
        meta.record_id,
        meta.arrival_index,
        meta.window_id,
        "" if meta.cable_id < 0 else meta.cable_id,
        meta.window_length,
        meta.n_valid,
        meta.reason_category,
    )


def _duplicate_rows(ledger: GlobalLedger):
    rows = []
    for metas in ledger.meta_by_batch.values():
        for meta in metas:
            if ledger.occurrence_count.get(meta.key, 0) <= 1:
                continue
            if meta.occurrence_rank == 1:
                disposition = (DUPLICATE_FIRST_COUNTED
                               if meta.counted_in_ledger
                               else DUPLICATE_FIRST_NOT_COUNTED)
            else:
                disposition = DUPLICATE_SUPPRESSED
            rows.append((
                meta.batch_id,
                meta.record_id,
                meta.arrival_index,
                meta.window_id,
                "" if meta.cable_id < 0 else meta.cable_id,
                meta.occurrence_rank,
                disposition,
                meta.counted_in_ledger,
                meta.observation_status,
                meta.owner_batch_id,
                meta.owner_record_id,
            ))
    return rows


def _process_batch(spec: BatchSpec, data: BatchData, model: FrozenModel,
                   ledger: GlobalLedger, chunk_windows: int) -> BatchResult:
    metas = []
    actual_cables: set[int] = set()
    for index in range(data.window_count):
        meta = _window_meta(data, index, model)
        owner = ledger.owners.get(meta.key)
        ledger.occurrence_count[meta.key] = ledger.occurrence_count.get(meta.key, 0) + 1
        meta.occurrence_rank = ledger.occurrence_count[meta.key]
        if owner is None:
            ledger.owners[meta.key] = meta
            meta.dedup_disposition = DISPOSITION_FIRST
            meta.owner = meta
            meta.counted_in_ledger = int(meta.observation_status == STATUS_NORMAL)
        else:
            meta.dedup_disposition = DISPOSITION_DUPLICATE
            meta.owner = owner
            meta.counted_in_ledger = 0
        if meta.cable_id >= 0:
            actual_cables.add(meta.cable_id)
        metas.append(meta)
    ledger.meta_by_batch[spec.batch_id] = metas

    local_cables = sorted(actual_cables)
    local_cable = {cable: position for position, cable in enumerate(local_cables)}
    vocab = model.vocab_size
    group_length = len(local_cables) * vocab
    group_state = np.zeros((group_length, model.state_count), dtype=np.float64)
    group_hits = np.zeros(group_length, dtype=np.int64)

    selected = [meta for meta in metas
                if meta.dedup_disposition == DISPOSITION_FIRST
                and meta.observation_status == STATUS_NORMAL]
    for start in range(0, len(selected), chunk_windows):
        _infer_normal_block(data, selected[start:start + chunk_windows],
                            local_cable, local_cables, model,
                            group_state, group_hits)

    # Same-batch and cross-batch duplicate rows expose the owner's exact answer.
    for meta in metas:
        if meta.owner is not None and meta.owner is not meta:
            meta.state = meta.owner.state
            meta.confidence = meta.owner.confidence

    counts = _count_cable_occurrences(metas, actual_cables)
    group_hits_dict: dict[tuple[int, int], int] = {}
    group_state_dict: dict[tuple[int, int], np.ndarray] = {}
    for flat_index in np.flatnonzero(group_hits):
        local = int(flat_index) // vocab
        index = int(flat_index) % vocab
        key = (local_cables[local], index)
        group_hits_dict[key] = int(group_hits[flat_index])
        group_state_dict[key] = group_state[flat_index].copy()

    index_hits = np.zeros(vocab, dtype=np.int64)
    index_state_sums = np.zeros((vocab, model.state_count), dtype=np.float64)
    for (_, index), state_sum in group_state_dict.items():
        index_hits[index] += group_hits_dict[(_, index)]
        index_state_sums[index] += state_sum

    return BatchResult(spec, metas, actual_cables, counts, index_hits,
                       index_state_sums, group_hits_dict, group_state_dict)


def run_pipeline(profile_path: str | Path, model_path: str | Path,
                 out_dir: str | Path, chunk_windows: int = 2048,
                 report_path: str | Path | None = None) -> dict:
    """Run every manifest batch, then write per-batch and global summaries."""
    started = time.perf_counter()
    model = load_model(model_path)
    specs = discover_batches(profile_path)
    if not specs:
        raise ValueError("input contains no batches")
    out_root = Path(out_dir)
    out_root.mkdir(parents=True, exist_ok=True)
    ledger = GlobalLedger(index_hits=np.zeros(model.vocab_size, dtype=np.int64),
                          index_state_sums=np.zeros(
                              (model.vocab_size, model.state_count),
                              dtype=np.float64))

    for spec in specs:
        data = load_batch(spec)
        result = _process_batch(spec, data, model, ledger, chunk_windows)
        ledger.batch_results.append(result)
        for cable_id, bucket in result.counts.items():
            _add_counts(ledger.cable_counts.setdefault(cable_id,
                                                       _new_cable_counts()),
                        bucket)
        ledger.index_hits += result.index_hits
        ledger.index_state_sums += result.index_state_sums
        for key, value in result.group_hits.items():
            ledger.group_hits[key] = ledger.group_hits.get(key, 0) + value
        for key, state_sum in result.group_state_sums.items():
            if key in ledger.group_state_sums:
                ledger.group_state_sums[key] += state_sum
            else:
                ledger.group_state_sums[key] = state_sum.copy()
        del data

    output_started = time.perf_counter()

    all_metas = []
    all_rejections = []
    for result in ledger.batch_results:
        batch_dir = out_root / "batches" / _safe_name(result.spec.batch_id)
        _remove_legacy_batch_outputs(batch_dir)
        _write_csv(batch_dir / "index_summary.csv",
                   index_fields(model.embedding_dim),
                   _index_rows(result.spec.batch_id, model, result.index_hits,
                               result.index_state_sums))
        _write_csv(batch_dir / "cable_summary.csv", CABLE_SUMMARY_FIELDS,
                   _cable_rows(result.spec.batch_id, model.projection,
                               result.counts,
                               result.group_hits, result.group_state_sums))
        _write_csv(batch_dir / "availability.csv", AVAILABILITY_FIELDS,
                   _availability_rows("batch", result.spec.batch_id,
                                      result.counts, result.group_hits))
        rejection_rows = [_rejection_row(meta) for meta in result.metas
                          if meta.observation_status == STATUS_REJECTED]
        all_metas.extend(result.metas)
        all_rejections.extend(rejection_rows)

    duplicate_rows = _duplicate_rows(ledger)

    _write_csv(out_root / "index_summary.csv",
               index_fields(model.embedding_dim),
               _index_rows("__global__", model, ledger.index_hits,
                           ledger.index_state_sums))
    _write_csv(out_root / "cable_summary.csv", CABLE_SUMMARY_FIELDS,
               _cable_rows("__global__", model.projection, ledger.cable_counts,
                           ledger.group_hits, ledger.group_state_sums))
    _write_csv(out_root / "availability.csv", AVAILABILITY_FIELDS,
               _availability_rows("global", "__global__",
                                  ledger.cable_counts, ledger.group_hits))
    _write_csv(out_root / "window_results.csv", WINDOW_FIELDS,
               [_window_row(meta) for meta in all_metas])
    _write_csv(out_root / "rejections.csv", REJECTION_FIELDS, all_rejections)
    _write_csv(out_root / "duplicate_ledger.csv", DUPLICATE_FIELDS,
               duplicate_rows)
    _write_csv(out_root / "batch_cable_sets.csv",
               ("batch_id", "cable_id"),
               ((result.spec.batch_id, cable)
                for result in ledger.batch_results
                for cable in sorted(result.actual_cables)))
    legacy_global = out_root / "cable_index_contributions.csv"
    if legacy_global.exists():
        legacy_global.unlink()

    elapsed = time.perf_counter() - started
    peak_kib = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    total_windows = sum(result.spec.window_count for result in ledger.batch_results)
    report = {
        "input": os.fspath(profile_path),
        "model": os.fspath(model_path),
        "batch_count": len(ledger.batch_results),
        "window_count": total_windows,
        "valid_window_count": sum(
            bucket["valid_window_count"] for bucket in ledger.cable_counts.values()),
        "valid_observation_count": sum(
            bucket["valid_observation_count"]
            for bucket in ledger.cable_counts.values()),
        "embedding_index_count": int(np.count_nonzero(ledger.index_hits)),
        "duplicate_arrival_count": len(duplicate_rows),
        "rejection_count": len(all_rejections),
        "elapsed_seconds": elapsed,
        "input_process_seconds": output_started - started,
        "output_write_seconds": time.perf_counter() - output_started,
        "throughput_windows_per_second": (
            float(total_windows) / elapsed if elapsed > 0 else 0.0),
        "peak_rss_mib": float(peak_kib) / 1024.0,
        "chunk_windows": int(chunk_windows),
    }
    destination = Path(report_path) if report_path else out_root / "run_report.json"
    destination.parent.mkdir(parents=True, exist_ok=True)
    with destination.open("w") as fh:
        json.dump(report, fh, indent=2, sort_keys=True)
    return report
