"""Input schema and identity rules for the vibration inference pipeline.

The corpus is JSONL.  Each line describes exactly one device inspection record.
Missing samples are represented by ``mask == false`` and may also carry
``null``/``NaN`` in the value array.  A record is never identified by a string
prefix or by its position in a batch: the stable identity is either an explicit
``record_id`` or the pair ``(device_id, inspection_period)``.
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


class DuplicateRecordKeyError(CorpusError):
    """Raised instead of silently merging two records with the same identity."""


@dataclass(frozen=True)
class DeviceRecord:
    """One device/period record with its original physical positions intact."""

    source_index: int
    device_id: str
    inspection_period: str
    values: np.ndarray
    valid: np.ndarray
    record_id: str | None
    key: str
    raw: dict[str, Any]

    @property
    def length(self) -> int:
        return int(self.values.shape[0])

    @property
    def valid_cycles(self) -> int:
        return int(self.valid.sum(dtype=np.int64))

    @property
    def invalid_cycles(self) -> int:
        return self.length - self.valid_cycles

    @property
    def identity(self) -> tuple[str, str]:
        return self.device_id, self.inspection_period

    def to_identity_dict(self) -> dict[str, Any]:
        return {
            "record_key": self.key,
            "record_id": self.record_id,
            "device_id": self.device_id,
            "inspection_period": self.inspection_period,
            "source_index": self.source_index,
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
    if mask.dtype.kind in "biu":
        return mask.astype(bool, copy=False)
    # Accept JSON booleans represented as 0/1, but reject arbitrary fractions.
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
    indices = _pick(record, ("missing_indices", "missing_positions"), required=False)
    if indices is not None:
        for item in indices:
            index = int(item)
            if index < 0 or index >= result.shape[0]:
                raise CorpusError(f"missing index out of range: {index}")
            result[index] = False

    spans = _pick(record, ("missing_spans", "missing_ranges"), required=False)
    if spans is not None:
        for span in spans:
            if not isinstance(span, (list, tuple)) or len(span) != 2:
                raise CorpusError(f"missing span must be [start, end): {span!r}")
            start, end = int(span[0]), int(span[1])
            if start < 0 or end < start or end > result.shape[0]:
                raise CorpusError(f"missing span out of range: {span!r}")
            result[start:end] = False
    return result


def record_key(device_id: str, inspection_period: str, record_id: str | None) -> str:
    """Return an unambiguous, order-independent key.

    ``unit separator`` cannot be confused with a prefix of another device id.
    If the source provides a unique ``record_id`` it takes precedence, allowing
    the same device/period to occur more than once without merging the rows.
    """

    if record_id is not None:
        return f"record_id:{record_id}"
    return f"device_period:{device_id}\x1f{inspection_period}"


def parse_record(
    record: dict[str, Any],
    *,
    source_index: int,
    source_dir: Path | None = None,
) -> DeviceRecord:
    if not isinstance(record, dict):
        raise CorpusError("each corpus line must be a JSON object")

    device_id = _normalise_text(
        _pick(record, ("device_id", "device_no", "device", "id")), "device_id"
    )
    inspection_period = _normalise_text(
        _pick(
            record,
            (
                "inspection_period",
                "inspection_period_id",
                "period_id",
                "period",
                "shift_id",
            ),
        ),
        "inspection_period",
    )
    record_id_raw = _pick(
        record, ("record_id", "inspection_id", "observation_id"), required=False
    )
    record_id = None if record_id_raw is None else _normalise_text(record_id_raw, "record_id")

    base_dir = source_dir or Path.cwd()
    values_path = _pick(record, ("values_path", "sequence_path"), required=False)
    values_declared = _pick(record, ("values", "sequence", "vibration", "samples"), required=False)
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
        raw_mask = _load_numeric_array(base_dir / str(mask_path), "mask_path")
        valid = _coerce_mask(raw_mask, values.shape[0])
    elif mask_declared is not None:
        valid = _coerce_mask(mask_declared, values.shape[0])
    else:
        valid = np.isfinite(values)

    valid = _apply_missing_specs(valid, record)
    if np.any(valid & ~np.isfinite(values)):
        bad = int(np.flatnonzero(valid & ~np.isfinite(values))[0])
        raise CorpusError(f"values[{bad}] is finite-required where mask is true")

    key = record_key(device_id, inspection_period, record_id)
    return DeviceRecord(
        source_index=source_index,
        device_id=device_id,
        inspection_period=inspection_period,
        values=values,
        valid=valid,
        record_id=record_id,
        key=key,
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


def iter_records(path: str | Path, *, reject_duplicate_keys: bool = True) -> Iterator[DeviceRecord]:
    path = Path(path)
    seen: set[str] = set()
    for index, payload in enumerate(read_jsonl(path)):
        record = parse_record(payload, source_index=index, source_dir=path.parent)
        if reject_duplicate_keys and record.key in seen:
            raise DuplicateRecordKeyError(
                "duplicate stable record key "
                f"{record.key!r}; provide a unique record_id for repeated device/period rows"
            )
        seen.add(record.key)
        yield record


def batched(records: Iterable[DeviceRecord], batch_size: int) -> Iterator[list[DeviceRecord]]:
    if batch_size < 1:
        raise ValueError("batch_size must be at least 1")
    batch: list[DeviceRecord] = []
    for record in records:
        batch.append(record)
        if len(batch) == batch_size:
            yield batch
            batch = []
    if batch:
        yield batch


def stable_sort_key(record: DeviceRecord | dict[str, Any]) -> tuple[str, str, str, str]:
    if isinstance(record, DeviceRecord):
        return (
            record.device_id,
            record.inspection_period,
            record.record_id or "",
            record.key,
        )
    return (
        str(record.get("device_id", "")),
        str(record.get("inspection_period", "")),
        str(record.get("record_id") or ""),
        str(record.get("record_key", "")),
    )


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
