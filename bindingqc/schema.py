"""Input schema and stable identity rules for the binding-quality corpus.

The corpus is UTF-8 JSONL; one line describes one binding-leaf observation
record.  Missing deformation samples are represented by ``mask == false``
(values may be ``null``/NaN at those positions).  A leaf is never identified by
its batch position: the stable identity is its explicit ``record_id``.
Repeated rows carrying the same ``record_id`` describe the same physical leaf
and are merged into a single result before any counting happens.
"""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path
from typing import Any, Iterable, Iterator, Sequence

import numpy as np


class CorpusError(ValueError):
    """Raised when a corpus record is malformed."""


@dataclass(frozen=True)
class LeafRecord:
    """One binding-leaf deformation record with its original positions intact."""

    source_index: int
    record_id: str
    batch_id: str
    values: np.ndarray
    valid: np.ndarray
    sample_weight: float
    occurrence: int
    key: str
    raw: dict[str, Any]

    @property
    def length(self) -> int:
        return int(self.values.shape[0])

    @property
    def valid_steps(self) -> int:
        return int(self.valid.sum(dtype=np.int64))

    @property
    def invalid_steps(self) -> int:
        return self.length - self.valid_steps

    def to_identity_dict(self) -> dict[str, Any]:
        return {
            "record_key": self.key,
            "record_id": self.record_id,
            "batch_id": self.batch_id,
            "source_index": self.source_index,
            "occurrence": self.occurrence,
        }


def _pick(record: dict[str, Any], names: Sequence[str], required: bool = True) -> Any:
    for name in names:
        if name in record:
            return record[name]
    if required:
        raise CorpusError(f"missing required field; expected one of {tuple(names)!r}")
    return None


def _normalise_text(value: Any, field_name: str) -> str:
    if value is None:
        raise CorpusError(f"{field_name} must not be null")
    text = str(value)
    if not text:
        raise CorpusError(f"{field_name} must not be empty")
    return text


def _load_numeric_array(path: Path, field_name: str) -> np.ndarray:
    if not path.exists():
        raise CorpusError(f"{field_name} does not exist: {path}")
    suffix = path.suffix.lower()
    if suffix == ".npy":
        return np.asarray(np.load(path, allow_pickle=False))
    if suffix == ".npz":
        with np.load(path, allow_pickle=False) as payload:
            if len(payload.files) != 1:
                raise CorpusError(
                    f"{field_name} NPZ must contain exactly one array, got {payload.files!r}"
                )
            return np.asarray(payload[payload.files[0]])
    raise CorpusError(f"unsupported {field_name} file type: {path.suffix}")


def _coerce_mask(raw_mask: Any, length: int) -> np.ndarray:
    mask = np.asarray(raw_mask)
    if mask.ndim != 1:
        raise CorpusError(f"mask must be one-dimensional, got shape {mask.shape}")
    if mask.shape[0] != length:
        raise CorpusError(
            f"mask length {mask.shape[0]} does not match values length {length}"
        )
    if mask.dtype.kind == "b":
        return mask.astype(bool, copy=False)
    if mask.dtype.kind in "iu":
        return mask.astype(bool, copy=False)
    try:
        numeric = mask.astype(np.float64)
    except (TypeError, ValueError) as exc:
        raise CorpusError("mask must contain booleans or 0/1 integers") from exc
    if not np.all(np.isfinite(numeric)):
        raise CorpusError("mask contains non-finite values")
    if not np.all((numeric == 0.0) | (numeric == 1.0)):
        raise CorpusError("mask values must be exactly 0 or 1")
    return numeric.astype(bool)


def _coerce_values(raw_values: Any, length: int | None = None) -> np.ndarray:
    array = np.asarray(raw_values)
    if array.ndim == 0:
        array = array.reshape(1)
    if array.ndim != 1:
        raise CorpusError(f"values must be one-dimensional, got shape {array.shape}")
    if length is not None and array.shape[0] != length:
        raise CorpusError(
            f"values length {array.shape[0]} does not match declared length {length}"
        )
    result = np.empty(array.shape[0], dtype=np.float64)
    for index, item in enumerate(array.tolist()):
        if item is None:
            result[index] = np.nan
            continue
        try:
            result[index] = float(item)
        except (TypeError, ValueError) as exc:
            raise CorpusError(f"values[{index}] is not numeric: {item!r}") from exc
    return result


def _apply_missing_specs(valid: np.ndarray, record: dict[str, Any]) -> np.ndarray:
    result = valid.copy()
    spans = record.get("missing_spans")
    if spans is not None:
        if not isinstance(spans, (list, tuple)):
            raise CorpusError("missing_spans must be a list of [start, end) pairs")
        for span in spans:
            if not isinstance(span, (list, tuple)) or len(span) != 2:
                raise CorpusError("each missing_span must be a [start, end) pair")
            start, end = int(span[0]), int(span[1])
            result[max(0, start) : min(result.shape[0], end)] = False
    indices = record.get("missing_indices")
    if indices is not None:
        if not isinstance(indices, (list, tuple)):
            raise CorpusError("missing_indices must be a list")
        for index in indices:
            pos = int(index)
            if 0 <= pos < result.shape[0]:
                result[pos] = False
    return result


def record_key(record_id: str) -> str:
    return f"record_id:{record_id}"


def parse_record(
    record: dict[str, Any],
    *,
    source_index: int = 0,
    source_dir: str | Path | None = None,
    occurrence: int = 0,
) -> LeafRecord:
    if not isinstance(record, dict):
        raise CorpusError("each corpus line must be a JSON object")

    record_id = _normalise_text(
        _pick(record, ("record_id", "leaf_id", "leaf_record_id")), "record_id"
    )
    batch_id = _normalise_text(
        _pick(record, ("batch_id", "process_batch_id", "workshop_batch", "batch")),
        "batch_id",
    )

    base_dir = Path(source_dir) if source_dir is not None else Path.cwd()
    values_path = _pick(record, ("values_path", "sequence_path"), required=False)
    values_declared = _pick(
        record, ("values", "sequence", "deformation", "observations", "samples"),
        required=False,
    )
    if values_path is not None:
        raw_values = _load_numeric_array(base_dir / str(values_path), "values_path")
    elif values_declared is not None:
        raw_values = values_declared
    else:
        raise CorpusError("missing required field; expected values, sequence or values_path")

    declared_length = _pick(record, ("length", "sequence_length"), required=False)
    length = None if declared_length is None else int(declared_length)
    values = _coerce_values(raw_values, length)

    mask_path = _pick(record, ("mask_path", "valid_mask_path"), required=False)
    mask_declared = _pick(
        record,
        ("mask", "valid_mask", "observed_mask", "availability_mask"),
        required=False,
    )
    if mask_path is not None:
        valid = _coerce_mask(_load_numeric_array(base_dir / str(mask_path), "mask_path"), values.shape[0])
    elif mask_declared is not None:
        valid = _coerce_mask(mask_declared, values.shape[0])
    else:
        valid = np.isfinite(values)

    valid = _apply_missing_specs(valid, record)
    if np.any(valid & ~np.isfinite(values)):
        bad = int(np.flatnonzero(valid & ~np.isfinite(values))[0])
        raise CorpusError(f"values[{bad}] is finite-required where mask is true")

    weight_raw = _pick(record, ("sample_weight", "weight"), required=False)
    if weight_raw is None:
        sample_weight = 1.0
    else:
        sample_weight = float(weight_raw)
        if not math.isfinite(sample_weight) or sample_weight <= 0.0:
            raise CorpusError("sample_weight must be finite and positive")

    return LeafRecord(
        source_index=int(source_index),
        record_id=record_id,
        batch_id=batch_id,
        values=values,
        valid=valid,
        sample_weight=sample_weight,
        occurrence=int(occurrence),
        key=record_key(record_id),
        raw=record,
    )


def read_jsonl(path: str | Path) -> Iterator[dict[str, Any]]:
    path = Path(path)
    with path.open("r", encoding="utf-8") as handle:
        for line_number, line in enumerate(handle, 1):
            if not line.strip():
                continue
            try:
                payload = json.loads(line)
            except json.JSONDecodeError as exc:
                raise CorpusError(f"{path}:{line_number}: invalid JSON: {exc}") from exc
            if not isinstance(payload, dict):
                raise CorpusError(f"{path}:{line_number}: expected a JSON object")
            yield payload


def iter_records(path: str | Path) -> Iterator[LeafRecord]:
    """Yield every raw row (repeated record_id rows included), tagged by occurrence."""

    path = Path(path)
    occurrences: dict[str, int] = {}
    for index, payload in enumerate(read_jsonl(path)):
        record = parse_record(payload, source_index=index, source_dir=path.parent)
        occurrence = occurrences.get(record.record_id, 0)
        occurrences[record.record_id] = occurrence + 1
        yield LeafRecord(
            source_index=record.source_index,
            record_id=record.record_id,
            batch_id=record.batch_id,
            values=record.values,
            valid=record.valid,
            sample_weight=record.sample_weight,
            occurrence=occurrence,
            key=record.key,
            raw=record.raw,
        )


def dedupe_records(records: Iterable[LeafRecord]) -> tuple[list[LeafRecord], dict[str, Any]]:
    """Merge repeated rows into one unique leaf per record_id before counting.

    The first occurrence defines the canonical row.  Duplicate payloads must not
    contradict the canonical batch assignment; a contradiction is reported
    instead of silently misattributing the leaf.
    """

    canonical: dict[str, LeafRecord] = {}
    duplicate_rows = 0
    batch_conflicts: list[dict[str, Any]] = []
    for record in records:
        existing = canonical.get(record.record_id)
        if existing is None:
            canonical[record.record_id] = record
            continue
        duplicate_rows += 1
        if record.batch_id != existing.batch_id:
            batch_conflicts.append(
                {
                    "record_id": record.record_id,
                    "canonical_batch_id": existing.batch_id,
                    "conflicting_batch_id": record.batch_id,
                    "source_index": record.source_index,
                }
            )
    unique = sorted(canonical.values(), key=lambda item: item.record_id)
    audit = {
        "raw_rows": sum(1 for _ in []) + len(unique) + duplicate_rows,
        "unique_leaves": len(unique),
        "duplicate_rows_merged": duplicate_rows,
        "duplicate_count_increment": 0,
        "batch_assignment_conflicts": batch_conflicts,
        "batch_assignment_conflict_count": len(batch_conflicts),
    }
    return unique, audit


def stable_sort_key(record: LeafRecord) -> tuple[str, str]:
    return record.record_id, record.batch_id


def batched(records: Iterable[LeafRecord], batch_size: int) -> Iterator[list[LeafRecord]]:
    if batch_size < 1:
        raise ValueError("batch_size must be at least 1")
    batch: list[LeafRecord] = []
    for record in records:
        batch.append(record)
        if len(batch) == batch_size:
            yield batch
            batch = []
    if batch:
        yield batch


def sha256_file(path: str | Path) -> str:
    digest = hashlib.sha256()
    with Path(path).open("rb") as handle:
        for block in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def json_safe(value: Any) -> Any:
    """Convert NumPy scalars/arrays and non-finite floats into JSON-safe values."""

    if isinstance(value, dict):
        return {str(k): json_safe(v) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [json_safe(v) for v in value]
    if isinstance(value, np.ndarray):
        return [json_safe(v) for v in value.tolist()]
    if isinstance(value, np.generic):
        value = value.item()
    if isinstance(value, float) and not math.isfinite(value):
        return None
    return value
