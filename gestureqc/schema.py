"""Corpus parsing and stable clip identity for keypoint action clips."""

from __future__ import annotations

from dataclasses import dataclass
import json
from pathlib import Path
from typing import Any, Iterable, Iterator, Sequence

import numpy as np


JOINT_COUNT = 21


class CorpusError(ValueError):
    """Raised when a corpus record cannot be interpreted safely."""


def _pick(record: dict[str, Any], names: Sequence[str], required: bool = True) -> Any:
    for name in names:
        if name in record:
            return record[name]
    if required:
        raise CorpusError(f"missing required field; expected one of {tuple(names)!r}")
    return None


def _text(value: Any, field: str) -> str:
    if value is None:
        raise CorpusError(f"{field} must not be null")
    text = str(value)
    if not text:
        raise CorpusError(f"{field} must not be empty")
    return text


def _integer(value: Any, field: str) -> int:
    if isinstance(value, bool) or value is None:
        raise CorpusError(f"{field} must be an integer")
    try:
        number = int(value)
    except (TypeError, ValueError) as exc:
        raise CorpusError(f"{field} must be an integer") from exc
    if float(value) != float(number):
        raise CorpusError(f"{field} must be an exact integer")
    return number


def _row_to_joint(row: Any) -> tuple[float, float, float]:
    values = list(row)
    if len(values) == 2:
        x, y = values
        visibility = 1.0
    elif len(values) >= 3:
        x, y = values[0], values[1]
        visibility = values[-1]
    else:
        raise CorpusError("each keypoint needs x, y and optional visibility")
    try:
        xf = float(x) if x is not None else np.nan
        yf = float(y) if y is not None else np.nan
        vf = float(visibility) if visibility is not None else 0.0
    except (TypeError, ValueError) as exc:
        raise CorpusError("keypoint coordinates and visibility must be numeric") from exc
    if not np.isfinite(vf):
        vf = 0.0
    if not np.isfinite(xf) or not np.isfinite(yf):
        xf, yf, vf = np.nan, np.nan, 0.0
    return xf, yf, vf


def _frame_from_mapping(frame: dict[str, Any], joints: int) -> tuple[np.ndarray, bool]:
    enabled = bool(frame.get("valid", frame.get("visible", True)))
    for key in ("keypoints", "joints", "points", "sequence"):
        if key in frame:
            return _frame_from_sequence(frame[key], joints), enabled
    if all(key in frame for key in ("x", "y")):
        xs = np.asarray(frame["x"], dtype=np.float64).reshape(-1)
        ys = np.asarray(frame["y"], dtype=np.float64).reshape(-1)
        vis_raw = frame.get("visibility", frame.get("vis", frame.get("v", None)))
        if vis_raw is None:
            vis = np.ones_like(xs)
        else:
            vis = np.asarray(vis_raw, dtype=np.float64).reshape(-1)
        if xs.size != joints or ys.size != joints or vis.size != joints:
            raise CorpusError("frame coordinate arrays must contain 21 keypoints")
        result = np.stack((xs, ys, vis), axis=1)
        result[~np.isfinite(result[:, :2]).all(axis=1)] = (np.nan, np.nan, 0.0)
        result[~np.isfinite(result[:, 2]), 2] = 0.0
        return result, enabled
    for key in ("values", "flat", "coordinates"):
        if key in frame:
            flat = np.asarray(frame[key], dtype=np.float64).reshape(-1)
            return _flat_to_frame(flat, joints), enabled
    raise CorpusError("frame object does not contain keypoint data")


def _flat_to_frame(flat: np.ndarray, joints: int) -> np.ndarray:
    if flat.size == joints * 3:
        return flat.reshape(joints, 3).copy()
    if flat.size == joints * 2:
        pairs = flat.reshape(joints, 2)
        return np.concatenate((pairs, np.ones((joints, 1))), axis=1)
    if flat.size == joints * 4:
        points = flat.reshape(joints, 4)
        return np.stack((points[:, 0], points[:, 1], points[:, 3]), axis=1)
    raise CorpusError(f"flattened frame has {flat.size} values, expected {joints * 2}, {joints * 3} or {joints * 4}")


def _frame_from_sequence(frame: Any, joints: int) -> np.ndarray:
    if isinstance(frame, dict):
        return _frame_from_mapping(frame, joints)[0]
    if not isinstance(frame, (list, tuple, np.ndarray)):
        raise CorpusError("frame must be a list, object or array")
    array = np.asarray(frame)
    if array.ndim == 1:
        try:
            numeric = array.astype(np.float64)
        except (TypeError, ValueError):
            numeric = None
        if numeric is not None:
            return _flat_to_frame(numeric, joints)
    if array.ndim == 2 and array.shape[0] == joints:
        result = np.empty((joints, 3), dtype=np.float64)
        for index, row in enumerate(array.tolist()):
            result[index] = _row_to_joint(row)
        return result
    raise CorpusError(f"frame must contain exactly {joints} keypoints")


def _frames_to_array(frames: Any, joints: int) -> tuple[np.ndarray, np.ndarray | None]:
    if not isinstance(frames, (list, tuple, np.ndarray)):
        raise CorpusError("frames must be a list or array")
    if isinstance(frames, np.ndarray):
        array = np.asarray(frames, dtype=np.float64)
        if array.ndim == 2 and array.shape[1] == joints * 3:
            array = array.reshape(array.shape[0], joints, 3)
        elif array.ndim == 3 and array.shape[1:] == (joints, 2):
            array = np.concatenate((array, np.ones((array.shape[0], joints, 1))), axis=2)
        elif array.ndim == 3 and array.shape[1] == joints and array.shape[2] >= 3:
            array = np.stack((array[:, :, 0], array[:, :, 1], array[:, :, -1]), axis=2)
        else:
            raise CorpusError(f"frames array has unsupported shape {array.shape}")
        return _sanitise_frames(array), None

    if len(frames) == 0:
        return np.empty((0, joints, 3), dtype=np.float64), None

    try:
        array = np.asarray(frames, dtype=np.float64)
    except (TypeError, ValueError):
        array = None
    if array is not None:
        if array.ndim == 2 and array.shape[1] == joints * 3:
            array = array.reshape(array.shape[0], joints, 3)
        elif array.ndim == 3 and array.shape[1:] == (joints, 2):
            array = np.concatenate((array, np.ones((array.shape[0], joints, 1))), axis=2)
        elif array.ndim == 3 and array.shape[1] == joints and array.shape[2] >= 3:
            array = np.stack((array[:, :, 0], array[:, :, 1], array[:, :, -1]), axis=2)
        else:
            array = None
    if array is not None:
        return _sanitise_frames(array), None

    result = np.empty((len(frames), joints, 3), dtype=np.float64)
    enabled = np.ones(len(frames), dtype=bool)
    for index, frame in enumerate(frames):
        if isinstance(frame, dict):
            result[index], enabled[index] = _frame_from_mapping(frame, joints)
        else:
            result[index] = _frame_from_sequence(frame, joints)
    return _sanitise_frames(result), enabled


def _sanitise_frames(array: np.ndarray) -> np.ndarray:
    if array.ndim != 3 or array.shape[1] != JOINT_COUNT or array.shape[2] != 3:
        raise CorpusError(f"frames must have shape (T, {JOINT_COUNT}, 3)")
    result = np.asarray(array, dtype=np.float64).copy()
    invalid_xy = ~np.isfinite(result[:, :, :2]).all(axis=2)
    invalid_v = ~np.isfinite(result[:, :, 2]) | (result[:, :, 2] < 0.0)
    result[invalid_xy] = (np.nan, np.nan, 0.0)
    result[invalid_v, 2] = 0.0
    return result


def _as_mask(raw: Any, length: int, field: str) -> np.ndarray:
    values = np.asarray(raw)
    if values.ndim != 1 or values.shape[0] != length:
        raise CorpusError(f"{field} must contain one flag per frame")
    if values.dtype.kind == "b":
        return values.astype(bool, copy=False)
    try:
        numeric = values.astype(np.float64)
    except (TypeError, ValueError) as exc:
        raise CorpusError(f"{field} must contain booleans or 0/1 values") from exc
    if not np.all(np.isfinite(numeric)) or not np.all((numeric == 0.0) | (numeric == 1.0)):
        raise CorpusError(f"{field} must contain booleans or 0/1 values")
    return numeric.astype(bool)


def _resolve_span(record: dict[str, Any], length: int, semantics: str) -> tuple[int, int, str | None]:
    explicit_exclusive = _pick(
        record,
        ("valid_end_exclusive", "frame_end_exclusive", "effective_end_exclusive"),
        required=False,
    )
    start_raw = _pick(
        record,
        ("valid_start", "valid_frame_start", "frame_start", "start_frame", "effective_start"),
        required=False,
    )
    end_raw = _pick(
        record,
        ("valid_end", "valid_frame_end", "frame_end", "end_frame", "effective_end"),
        required=False,
    )
    if explicit_exclusive is not None:
        end_raw = explicit_exclusive
        end_is_exclusive = True
    else:
        end_is_exclusive = False

    if start_raw is None:
        start = 0
    else:
        start = _integer(start_raw, "valid_start")
    if end_raw is None:
        end = length
        if start_raw is None:
            return 0, length, None
    else:
        end_value = _integer(end_raw, "valid_end")
        if end_is_exclusive:
            end = end_value
        elif semantics == "exclusive":
            end = end_value
        elif semantics == "inclusive":
            end = end_value + 1
        elif end_value == length or end_value > length - 1:
            end = end_value
        else:
            end = end_value + 1

    if start < 0 or end < 0 or start > length or end > length:
        return 0, 0, "valid_range_out_of_bounds"
    if end <= start:
        return 0, 0, "empty_valid_range"
    return start, end, None


@dataclass(frozen=True)
class ClipRecord:
    source_index: int
    clip_id: str
    session_id: str
    occurrence: int
    record_key: str
    values: np.ndarray
    declared_start: int
    declared_end_exclusive: int
    raw_frame_count: int
    ignored_invalid_frames: int
    undecidable_reason: str | None
    raw: dict[str, Any]

    @property
    def valid_frame_count(self) -> int:
        return int(self.values.shape[0])

    @property
    def is_decidable(self) -> bool:
        return self.undecidable_reason is None


def parse_record(
    payload: dict[str, Any],
    *,
    source_index: int,
    occurrence: int,
    joints: int = JOINT_COUNT,
    visibility_threshold: float = 0.05,
    min_valid_frames: int = 2,
    range_semantics: str = "auto",
) -> ClipRecord:
    if not isinstance(payload, dict):
        raise CorpusError("each corpus record must be a JSON object")
    clip_id = _text(
        _pick(payload, ("clip_id", "fragment_id", "segment_id", "clip_uid", "action_id", "id")),
        "clip_id",
    )
    session_id = _text(
        _pick(payload, ("session_id", "recording_session", "recording_id", "session", "take_session"), "session_id"),
        "session_id",
    )
    frames_raw = _pick(payload, ("frames", "keypoints", "sequence", "joints", "samples", "observations"))
    frames, frame_enabled = _frames_to_array(frames_raw, joints)
    length = int(frames.shape[0])
    start, end, span_error = _resolve_span(payload, length, range_semantics)

    frame_mask = np.zeros(length, dtype=bool)
    if end > start:
        frame_mask[start:end] = True
    raw_mask = _pick(payload, ("valid_mask", "frame_mask", "frame_valid", "mask"), required=False)
    if raw_mask is not None:
        frame_mask &= _as_mask(raw_mask, length, "valid_mask")
    if frame_enabled is not None and len(frame_enabled) == length:
        frame_mask &= frame_enabled

    visible = np.isfinite(frames[:, :, :2]).all(axis=2) & (
        frames[:, :, 2] >= float(visibility_threshold)
    )
    frame_mask &= visible.any(axis=1)
    selected = frames[frame_mask]
    valid_count = int(selected.shape[0])
    reason: str | None = None
    if span_error is not None:
        reason = span_error
    elif valid_count == 0:
        reason = "all_frames_invalid"
    elif valid_count == 1:
        reason = "single_valid_frame"
    elif valid_count < max(2, int(min_valid_frames)):
        reason = "below_min_valid_frames"

    if reason is not None:
        selected = np.empty((0, joints, 3), dtype=np.float32)
    else:
        selected = np.asarray(selected, dtype=np.float32)

    ignored = max(0, min(length, max(end, start)) - max(0, start)) - valid_count
    ignored = max(0, ignored)
    record_key = f"clip:{clip_id}|occurrence:{occurrence}|source:{source_index}"
    return ClipRecord(
        source_index=source_index,
        clip_id=clip_id,
        session_id=session_id,
        occurrence=occurrence,
        record_key=record_key,
        values=selected,
        declared_start=start,
        declared_end_exclusive=end,
        raw_frame_count=length,
        ignored_invalid_frames=ignored,
        undecidable_reason=reason,
        raw=payload,
    )


def _npz_strings(payload: np.lib.npyio.NpzFile, names: Sequence[str], count: int) -> np.ndarray:
    for name in names:
        if name in payload:
            values = np.asarray(payload[name])
            if values.ndim != 1 or values.shape[0] != count:
                raise CorpusError(f"NPZ field {name!r} must have one value per record")
            return values.astype(str)
    raise CorpusError(f"NPZ corpus needs one of {tuple(names)!r}")


def _npz_records(path: Path, **parse_options: Any) -> list[ClipRecord]:
    with np.load(path, allow_pickle=False) as payload:
        if "frames" in payload:
            frames = np.asarray(payload["frames"])
        elif "values" in payload:
            frames = np.asarray(payload["values"])
        else:
            raise CorpusError("NPZ corpus needs a frames or values array")
        if frames.ndim != 3 or frames.shape[1] != JOINT_COUNT or frames.shape[2] not in (2, 3, 4):
            raise CorpusError("NPZ frames must have shape (total_frames, 21, 2/3/4)")
        if "offsets" in payload:
            offsets = np.asarray(payload["offsets"], dtype=np.int64)
            count = offsets.size - 1
        elif "lengths" in payload:
            lengths = np.asarray(payload["lengths"], dtype=np.int64)
            offsets = np.concatenate(([0], np.cumsum(lengths))).astype(np.int64)
            count = lengths.size
        else:
            raise CorpusError("NPZ corpus needs offsets or lengths")
        if offsets.ndim != 1 or offsets.size < 1 or offsets[-1] > frames.shape[0]:
            raise CorpusError("NPZ offsets are inconsistent with the frame array")
        clip_ids = _npz_strings(payload, ("clip_ids", "fragment_ids", "ids"), count)
        session_ids = _npz_strings(payload, ("session_ids", "recording_sessions", "sessions"), count)
        valid_start = np.asarray(payload["valid_start"], dtype=np.int64) if "valid_start" in payload else None
        valid_end = np.asarray(payload["valid_end"], dtype=np.int64) if "valid_end" in payload else None
        valid_end_exclusive = (
            np.asarray(payload["valid_end_exclusive"], dtype=np.int64)
            if "valid_end_exclusive" in payload
            else None
        )
        valid_mask = np.asarray(payload["frame_valid"], dtype=bool) if "frame_valid" in payload else None
        rows: list[ClipRecord] = []
        occurrences: dict[str, int] = {}
        mask_cursor = 0
        for index in range(count):
            left, right = int(offsets[index]), int(offsets[index + 1])
            clip_id = str(clip_ids[index])
            occurrence = occurrences.get(clip_id, 0)
            occurrences[clip_id] = occurrence + 1
            row: dict[str, Any] = {
                "clip_id": clip_id,
                "session_id": str(session_ids[index]),
                "frames": frames[left:right],
            }
            if valid_start is not None:
                row["valid_start"] = int(valid_start[index])
            if valid_end_exclusive is not None:
                row["valid_end_exclusive"] = int(valid_end_exclusive[index])
            elif valid_end is not None:
                row["valid_end"] = int(valid_end[index])
            if valid_mask is not None:
                row["valid_mask"] = valid_mask[mask_cursor : mask_cursor + (right - left)]
            mask_cursor += right - left
            rows.append(parse_record(row, source_index=index, occurrence=occurrence, **parse_options))
        return rows


def _iter_payloads(path: Path) -> Iterator[dict[str, Any]]:
    suffix = path.suffix.lower()
    if suffix == ".jsonl":
        with path.open("r", encoding="utf-8") as handle:
            for line_number, line in enumerate(handle, 1):
                if not line.strip():
                    continue
                try:
                    payload = json.loads(line)
                except json.JSONDecodeError as exc:
                    raise CorpusError(f"invalid JSON on line {line_number}: {exc}") from exc
                if not isinstance(payload, dict):
                    raise CorpusError(f"line {line_number} is not a JSON object")
                yield payload
        return
    if suffix == ".json":
        try:
            payload = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            raise CorpusError(f"cannot read JSON corpus: {exc}") from exc
        if isinstance(payload, list):
            rows = payload
        elif isinstance(payload, dict):
            rows = payload.get("records", payload.get("clips", payload.get("results")))
        else:
            rows = None
        if not isinstance(rows, list):
            raise CorpusError("JSON corpus must be a list or contain a records list")
        for row in rows:
            if not isinstance(row, dict):
                raise CorpusError("each JSON corpus record must be an object")
            yield row
        return
    raise CorpusError(f"unsupported corpus extension: {path.suffix}")


def load_records(
    path: str | Path,
    *,
    joints: int = JOINT_COUNT,
    visibility_threshold: float = 0.05,
    min_valid_frames: int = 2,
    range_semantics: str = "auto",
) -> list[ClipRecord]:
    corpus_path = Path(path)
    if not corpus_path.exists():
        raise CorpusError(f"corpus does not exist: {corpus_path}")
    options = {
        "joints": joints,
        "visibility_threshold": visibility_threshold,
        "min_valid_frames": min_valid_frames,
        "range_semantics": range_semantics,
    }
    if corpus_path.suffix.lower() == ".npz":
        return _npz_records(corpus_path, **options)
    records: list[ClipRecord] = []
    occurrences: dict[str, int] = {}
    for index, payload in enumerate(_iter_payloads(corpus_path)):
        clip_id = _text(
            _pick(payload, ("clip_id", "fragment_id", "segment_id", "clip_uid", "action_id", "id")),
            "clip_id",
        )
        occurrence = occurrences.get(clip_id, 0)
        occurrences[clip_id] = occurrence + 1
        records.append(
            parse_record(payload, source_index=index, occurrence=occurrence, **options)
        )
    return records


def iter_records(path: str | Path, **options: Any) -> Iterable[ClipRecord]:
    yield from load_records(path, **options)
