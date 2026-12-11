from __future__ import annotations

import json
import math
import re
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Iterator

import numpy as np

from .errors import E_INVALID_CORPUS, E_SEQUENCE_TOO_LONG, RootEmbedError


PLANT_ALIASES = (
    "plant_id",
    "plant_no",
    "plant_number",
    "plant",
    "plantId",
    "植株编号",
    "植株号",
)
BATCH_ALIASES = (
    "observation_batch",
    "observation_batch_id",
    "batch_id",
    "batch",
    "observation_period",
    "observation_batch_no",
    "batch_no",
    "观测批次",
    "观测批号",
)
FREQUENCY_ALIASES = (
    "frequency",
    "frequency_tag",
    "freq",
    "freq_tag",
    "frequency_marker",
    "观测频率标记",
    "频率标记",
)
SEQUENCE_ALIASES = (
    "growth",
    "growth_sequence",
    "sequence",
    "values",
    "observations",
    "observation",
    "growth_values",
    "growth_sequence_values",
    "root_growth",
    "生长序列",
    "观测序列",
)
MASK_ALIASES = ("mask", "valid_mask", "observation_mask", "mask_values")
DESCRIPTION_ALIASES = (
    "description",
    "desc",
    "text",
    "root_description",
    "observation_description",
    "notes",
    "root_observation",
    "phenotype_description",
    "observation_text",
    "根系描述",
    "描述",
)
SAMPLE_ID_ALIASES = ("sample_id", "sample", "record_id", "ticket", "id", "uid")
TOKEN_ALIASES = ("tokens", "description_tokens", "words", "token_list", "词列表")
MISSING_ALIASES = (
    "missing_sequence",
    "sequence_missing",
    "observation_missing",
    "missing_observations",
    "整段观测缺失",
)


def _pick(record: dict[str, Any], aliases: tuple[str, ...], default: Any = None) -> Any:
    for key in aliases:
        if key in record:
            return record[key]
    return default


def _to_text(value: Any, *, field: str, index: int) -> str:
    if value is None:
        return ""
    if isinstance(value, (dict, list, tuple)):
        raise RootEmbedError(
            E_INVALID_CORPUS,
            f"sample {index}: {field} must be scalar text",
        )
    return str(value).strip()


def _to_bool(value: Any) -> bool:
    if isinstance(value, str):
        return value.strip().lower() in {"1", "true", "yes", "y", "是", "缺失", "missing"}
    return bool(value)


def _parse_number(value: Any) -> float:
    if value is None:
        return math.nan
    if isinstance(value, str):
        value = value.strip()
        if value == "" or value.lower() in {"null", "none", "nan", "na", "n/a", "missing", "缺测"}:
            return math.nan
    try:
        return float(value)
    except Exception:
        return math.nan


def _parse_sequence_value(value: Any, *, index: int) -> tuple[Any, Any]:
    if isinstance(value, dict):
        values = _pick(value, ("values", "sequence", "growth", "observations"))
        mask = _pick(value, MASK_ALIASES)
        return values, mask
    return value, None


def _parse_sequence_text(value: str) -> list[Any]:
    value = value.strip()
    if not value:
        return []
    if value.startswith("["):
        try:
            parsed = json.loads(value)
            if isinstance(parsed, list):
                return parsed
        except json.JSONDecodeError:
            pass
    return [item for item in re.split(r"[\s,;]+", value) if item]


@dataclass
class ParsedRecord:
    raw_index: int
    sample_id: str
    plant_id: str
    batch_id: str
    frequency_tag: str
    description: str
    description_tokens: list[str] | None
    values: np.ndarray
    valid_mask: np.ndarray
    sequence_present: bool
    sequence_length: int
    explicit_missing_sequence: bool = False
    description_present: bool = False
    extra: dict[str, Any] = field(default_factory=dict)

    @property
    def key(self) -> str:
        return f"{self.plant_id}\x1f{self.batch_id}"

    @property
    def missing_sequence(self) -> bool:
        return self.explicit_missing_sequence or not self.sequence_present


def parse_record(record: Any, raw_index: int, *, max_sequence_length: int = 512) -> ParsedRecord:
    if not isinstance(record, dict):
        raise RootEmbedError(E_INVALID_CORPUS, f"sample {raw_index}: record must be a JSON object")
    plant = _to_text(_pick(record, PLANT_ALIASES), field="plant_id", index=raw_index)
    batch = _to_text(_pick(record, BATCH_ALIASES), field="observation_batch", index=raw_index)
    if not plant:
        raise RootEmbedError(E_INVALID_CORPUS, f"sample {raw_index}: plant_id is required")
    if not batch:
        raise RootEmbedError(E_INVALID_CORPUS, f"sample {raw_index}: observation_batch is required")
    sample_raw = _pick(record, SAMPLE_ID_ALIASES)
    sample_id = str(sample_raw).strip() if sample_raw not in (None, "") else f"S{raw_index + 1:06d}"
    frequency = _to_text(_pick(record, FREQUENCY_ALIASES, "__default__"), field="frequency", index=raw_index)
    if not frequency:
        frequency = "__default__"

    description_raw = _pick(record, DESCRIPTION_ALIASES, "")
    description_tokens: list[str] | None = None
    if isinstance(description_raw, dict):
        description_text = _to_text(
            description_raw.get("text", description_raw.get("description", "")),
            field="description",
            index=raw_index,
        )
        token_raw = description_raw.get("tokens", description_raw.get("words"))
        if isinstance(token_raw, (list, tuple)):
            description_tokens = [str(item) for item in token_raw if str(item)]
    elif isinstance(description_raw, (list, tuple)):
        description_tokens = [str(item) for item in description_raw if str(item)]
        description_text = " ".join(description_tokens)
    else:
        description_text = _to_text(description_raw, field="description", index=raw_index)
    token_raw = _pick(record, TOKEN_ALIASES)
    if token_raw is not None:
        if isinstance(token_raw, str):
            try:
                parsed_tokens = json.loads(token_raw)
            except json.JSONDecodeError:
                parsed_tokens = [item for item in re.split(r"[\s,;]+", token_raw) if item]
            if isinstance(parsed_tokens, list):
                description_tokens = [str(item) for item in parsed_tokens if str(item)]
        elif isinstance(token_raw, (list, tuple)):
            description_tokens = [str(item) for item in token_raw if str(item)]

    sequence_raw = _pick(record, SEQUENCE_ALIASES)
    sequence_payload, mask_raw = _parse_sequence_value(sequence_raw, index=raw_index)
    if isinstance(sequence_payload, str):
        sequence_payload = _parse_sequence_text(sequence_payload)
    explicit_missing = _to_bool(_pick(record, MISSING_ALIASES, False))

    if sequence_payload is None:
        values_raw: list[Any] = []
    else:
        try:
            values_raw = list(sequence_payload)
        except TypeError as exc:
            raise RootEmbedError(
                E_INVALID_CORPUS,
                f"sample {raw_index}: growth sequence must be a one-dimensional array",
            ) from exc
    if len(values_raw) > max_sequence_length:
        raise RootEmbedError(
            E_SEQUENCE_TOO_LONG,
            f"sample {raw_index}: growth sequence has {len(values_raw)} points (limit {max_sequence_length})",
            {"sample_index": raw_index, "length": len(values_raw), "limit": max_sequence_length},
        )
    values = np.asarray([_parse_number(item) for item in values_raw], dtype=np.float64)
    if mask_raw is None:
        mask = np.isfinite(values)
    else:
        try:
            mask_list = list(mask_raw)
        except TypeError as exc:
            raise RootEmbedError(
                E_INVALID_CORPUS,
                f"sample {raw_index}: mask must be a one-dimensional array",
            ) from exc
        if len(mask_list) != len(values):
            raise RootEmbedError(
                E_INVALID_CORPUS,
                f"sample {raw_index}: mask length {len(mask_list)} does not match sequence length {len(values)}",
            )
        mask = np.asarray([_to_bool(item) for item in mask_list], dtype=bool)
    mask = mask & np.isfinite(values)
    present = bool(values.shape[0] > 0 and np.any(mask)) and not explicit_missing
    description_present = bool(description_text.strip() or description_tokens)
    return ParsedRecord(
        raw_index=raw_index,
        sample_id=sample_id,
        plant_id=plant,
        batch_id=batch,
        frequency_tag=frequency,
        description=description_text,
        description_tokens=description_tokens,
        values=values,
        valid_mask=mask,
        sequence_present=present,
        sequence_length=int(values.shape[0]),
        explicit_missing_sequence=explicit_missing,
        description_present=description_present,
    )


class CorpusIterator:
    """Streaming JSONL reader with a JSON-array fallback."""

    def __init__(self, path: str | Path, *, max_sequence_length: int = 512):
        self.path = Path(path)
        self.max_sequence_length = max_sequence_length

    def __iter__(self) -> Iterator[ParsedRecord]:
        suffix = self.path.suffix.lower()
        if suffix in {".json", ".jsonl", ".ndjson"}:
            with open(self.path, "r", encoding="utf-8-sig") as handle:
                first = ""
                while True:
                    char = handle.read(1)
                    if not char:
                        break
                    if not char.isspace():
                        first = char
                        break
                if first == "[":
                    handle.seek(0)
                    try:
                        values = json.load(handle)
                    except json.JSONDecodeError as exc:
                        raise RootEmbedError(E_INVALID_CORPUS, f"cannot parse corpus JSON: {exc}") from exc
                    for index, record in enumerate(values):
                        yield parse_record(record, index, max_sequence_length=self.max_sequence_length)
                    return
                handle.seek(0)
                index = 0
                for line in handle:
                    line = line.strip()
                    if not line:
                        continue
                    try:
                        record = json.loads(line)
                    except json.JSONDecodeError as exc:
                        raise RootEmbedError(
                            E_INVALID_CORPUS,
                            f"sample {index}: invalid JSONL: {exc}",
                        ) from exc
                    yield parse_record(record, index, max_sequence_length=self.max_sequence_length)
                    index += 1
                return
        try:
            value = json.loads(self.path.read_text(encoding="utf-8-sig"))
        except Exception as exc:
            raise RootEmbedError(E_INVALID_CORPUS, f"unsupported corpus file: {self.path}") from exc
        if isinstance(value, list):
            for index, record in enumerate(value):
                yield parse_record(record, index, max_sequence_length=self.max_sequence_length)
        else:
            yield parse_record(value, 0, max_sequence_length=self.max_sequence_length)


def sample_key(plant_id: str, batch_id: str) -> str:
    return f"{plant_id}\x1f{batch_id}"
