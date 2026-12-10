"""Deterministic local corpora for development, tests and resource checks."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Iterable

import numpy as np

from .schema import json_safe, sha256_file


def _signal(length: int, pattern: int, seed: int) -> np.ndarray:
    if length <= 0:
        return np.empty(0, dtype=np.float64)
    rng = np.random.default_rng(seed)
    t = np.arange(length, dtype=np.float64)
    if pattern % 4 == 0:
        values = 2.0 * np.sin(2.0 * np.pi * t / 17.0)
    elif pattern % 4 == 1:
        values = 1.5 * np.sign(np.sin(2.0 * np.pi * t / 29.0))
    elif pattern % 4 == 2:
        values = 0.8 * np.sin(2.0 * np.pi * t / 11.0) + 0.002 * t
    else:
        values = 0.5 * rng.normal(size=length)
        impulse_positions = np.arange(17, length, 113)
        values[impulse_positions] += 4.0
    values += 0.03 * rng.normal(size=length)
    return np.asarray(values, dtype=np.float64)


def _mask_with_spans(length: int, spans: Iterable[tuple[int, int]]) -> np.ndarray:
    mask = np.ones(length, dtype=bool)
    for start, end in spans:
        mask[max(0, start) : min(length, end)] = False
    return mask


def _payload(
    *,
    device_id: str,
    period: str,
    length: int,
    pattern: int,
    seed: int,
    valid: np.ndarray | None = None,
    null_invalid: bool = False,
    record_id: str | None = None,
    case: str = "regular",
    missing_spec: dict[str, Any] | None = None,
) -> dict[str, Any]:
    values = _signal(length, pattern, seed)
    if valid is None:
        valid = np.ones(length, dtype=bool)
    valid = np.asarray(valid, dtype=bool)
    if valid.shape != values.shape:
        raise ValueError("valid mask and values must have matching shapes")

    value_list: list[float | None] = []
    for value, is_valid in zip(values.tolist(), valid.tolist()):
        if not is_valid and null_invalid:
            value_list.append(None)
        else:
            value_list.append(round(float(value), 7))
    payload: dict[str, Any] = {
        "device_id": device_id,
        "inspection_period": period,
        "values": value_list,
        "mask": [bool(value) for value in valid.tolist()],
        "case": case,
    }
    if record_id is not None:
        payload["record_id"] = record_id
    if missing_spec:
        payload.update(missing_spec)
    return payload


def sample_records(seed: int = 20261211) -> list[dict[str, Any]]:
    """A compact corpus covering short, long, empty, missing and identity edges."""

    records: list[dict[str, Any]] = []
    period = "2026-12-11T00:00/2026-12-11T04:00"

    # Fully empty and fully missing records.
    records.append(_payload(device_id="PREFIX-1", period=period, length=0, pattern=0, seed=seed, case="empty_sequence"))
    records.append(
        _payload(
            device_id="PREFIX-10",
            period=period,
            length=96,
            pattern=1,
            seed=seed + 1,
            valid=np.zeros(96, dtype=bool),
            null_invalid=True,
            case="fully_missing",
        )
    )

    # Exactly one valid cycle at the head, middle and tail.
    for index, position in enumerate((0, 31, 63)):
        valid = np.zeros(64, dtype=bool)
        valid[position] = True
        records.append(
            _payload(
                device_id=f"PREFIX-{100 + index}",
                period=period,
                length=64,
                pattern=2 + index,
                seed=seed + 10 + index,
                valid=valid,
                null_invalid=True,
                case=f"single_valid_{('head', 'middle', 'tail')[index]}",
            )
        )

    # The same equipment number in a different inspection period must remain a
    # separate row.  Its prefix also collides with PREFIX-1 and PREFIX-10.
    records.append(
        _payload(
            device_id="PREFIX-1",
            period="2026-12-11T04:00/2026-12-11T08:00",
            length=257,
            pattern=0,
            seed=seed + 20,
            case="duplicate_device_across_periods",
        )
    )
    records.append(
        _payload(
            device_id="PREFIX-1001",
            period=period,
            length=513,
            pattern=1,
            seed=seed + 21,
            record_id="explicit-record-1001",
            case="explicit_record_id",
        )
    )

    # Missing prefix, middle and suffix at several lengths.
    for length in (41, 64, 97, 511, 2048, 4097):
        records.append(
            _payload(
                device_id=f"HEAD-{length:04d}",
                period=period,
                length=length,
                pattern=length,
                seed=seed + 100 + length,
                valid=_mask_with_spans(length, ((0, max(1, length // 3)),)),
                null_invalid=length < 1000,
                case="missing_head",
            )
        )
        records.append(
            _payload(
                device_id=f"MID-{length:04d}",
                period=period,
                length=length,
                pattern=length + 1,
                seed=seed + 200 + length,
                valid=_mask_with_spans(
                    length,
                    ((length // 3, max(length // 3 + 1, (2 * length) // 3)),),
                ),
                null_invalid=length < 1000,
                case="missing_middle",
            )
        )
        records.append(
            _payload(
                device_id=f"TAIL-{length:04d}",
                period=period,
                length=length,
                pattern=length + 2,
                seed=seed + 300 + length,
                valid=_mask_with_spans(length, ((max(0, (2 * length) // 3), length),)),
                null_invalid=length < 1000,
                case="missing_tail",
            )
        )

    # A long sequence with sparse holes, a few very short valid runs and a
    # record whose mask is declared by spans instead of an explicit array.
    sparse_valid = np.ones(3000, dtype=bool)
    sparse_valid[3:8] = False
    sparse_valid[997:1101] = False
    sparse_valid[2500:2504] = False
    records.append(
        _payload(
            device_id="LONG-SPARSE",
            period=period,
            length=3000,
            pattern=3,
            seed=seed + 400,
            valid=sparse_valid,
            case="long_sparse_missing",
        )
    )
    for index, length in enumerate((17, 19, 23, 29, 31, 37)):
        records.append(
            _payload(
                device_id=f"SHORT-{length:02d}",
                period=period,
                length=length,
                pattern=index,
                seed=seed + 500 + index,
                case="short_sequence",
            )
        )

    # Missing positions can also be declared by spans; values remain numeric
    # and must still be excluded by the mask.
    records.append(
        _payload(
            device_id="SPAN-DECLARED",
            period=period,
            length=700,
            pattern=2,
            seed=seed + 600,
            valid=_mask_with_spans(700, ((0, 70), (330, 370))),
            null_invalid=False,
            case="missing_spans_metadata",
            missing_spec={"missing_spans": [[0, 70], [330, 370]]},
        )
    )

    # Fill the rest with mixed lengths while keeping identity strings distinct.
    for index in range(24):
        length = (19, 32, 48, 79, 128, 255, 512, 1024)[index % 8]
        valid = _mask_with_spans(
            length,
            (((index * 13) % max(1, length // 3), (index * 13) % max(1, length // 3) + 3),),
        )
        records.append(
            _payload(
                device_id=f"MIXED-{index:03d}",
                period=period,
                length=length,
                pattern=index,
                seed=seed + 700 + index,
                valid=valid,
                null_invalid=index % 2 == 0,
                case="mixed_length",
            )
        )
    return records


def _benchmark_lengths(devices: int, average_length: int) -> list[int]:
    if devices <= 0:
        raise ValueError("devices must be positive")
    if average_length < 8:
        raise ValueError("average_length must be at least 8")
    edge = [0, 1, 1, 1, 31, 64, 97, 129, 257, 513, 1024, average_length, average_length, 2 * average_length, 3 * average_length]
    lengths = edge[: min(len(edge), devices)]
    if len(lengths) >= devices:
        return lengths[:devices]

    remaining = devices - len(lengths)
    delta = max(8, average_length // 3)
    short = max(2, average_length - delta)
    long = average_length + delta
    pairs = remaining // 2
    lengths.extend([short, long] * pairs)
    if remaining % 2:
        lengths.append(average_length)

    target = devices * average_length
    current = sum(lengths)
    delta_total = target - current
    cursor = len(edge)
    while delta_total != 0 and cursor < len(lengths):
        if delta_total > 0:
            step = min(delta_total, 97)
            lengths[cursor] += step
            delta_total -= step
        else:
            step = min(-delta_total, max(1, lengths[cursor] - 2))
            lengths[cursor] -= step
            delta_total += step
        cursor += 1
    if delta_total != 0:
        lengths[-1] += delta_total
    return lengths


def benchmark_records(
    devices: int = 4000,
    average_length: int = 512,
    *,
    seed: int = 20261211,
    null_invalid: bool = False,
) -> Iterable[dict[str, Any]]:
    lengths = _benchmark_lengths(devices, average_length)
    period = f"2026-12-11:avg-{average_length}"
    for index, length in enumerate(lengths):
        if index < 4:
            valid = np.zeros(length, dtype=bool) if index == 0 else (
                np.zeros(length, dtype=bool) if length else np.empty(0, dtype=bool)
            )
            case = "empty_sequence" if length == 0 else "fully_missing"
        elif index < 7:
            valid = np.zeros(length, dtype=bool)
            position = (0, length // 2, max(0, length - 1))[index - 4]
            valid[position] = True
            case = "single_valid_cycle"
        elif index % 3 == 0:
            valid = _mask_with_spans(length, ((0, max(1, length // 5)),))
            case = "missing_head"
        elif index % 3 == 1:
            valid = _mask_with_spans(
                length, ((length // 3, max(length // 3 + 1, (2 * length) // 3)),)
            )
            case = "missing_middle"
        else:
            valid = _mask_with_spans(length, ((max(0, (4 * length) // 5), length),))
            case = "missing_tail"

        # Regular long records also contain a small deterministic gap so the
        # benchmark exercises mask-aware normalisation, not only short edges.
        if index >= 7 and length >= 32:
            gap_start = (index * 43) % max(1, length - 3)
            valid[gap_start : gap_start + 3] = False

        yield _payload(
            device_id=f"BENCH-{average_length}-{index:06d}",
            period=period,
            length=length,
            pattern=index,
            seed=seed + index * 17,
            valid=valid,
            null_invalid=null_invalid,
            case=case,
        )


def _write_jsonl(path: Path, records: Iterable[dict[str, Any]]) -> dict[str, Any]:
    path.parent.mkdir(parents=True, exist_ok=True)
    count = 0
    total_positions = 0
    total_valid = 0
    min_length: int | None = None
    max_length = 0
    with path.open("w", encoding="utf-8") as handle:
        for record in records:
            values = record["values"]
            mask = record.get("mask")
            length = len(values)
            valid = sum(bool(item) for item in mask) if mask is not None else length
            count += 1
            total_positions += length
            total_valid += valid
            min_length = length if min_length is None else min(min_length, length)
            max_length = max(max_length, length)
            handle.write(json.dumps(json_safe(record), ensure_ascii=False, separators=(",", ":")) + "\n")
    return {
        "records": count,
        "total_positions": total_positions,
        "total_valid_positions": total_valid,
        "average_length": (total_positions / count) if count else 0.0,
        "min_length": 0 if min_length is None else min_length,
        "max_length": max_length,
        "sha256": sha256_file(path),
        "path": str(path),
    }


def write_sample_corpus(directory: str | Path, *, seed: int = 20261211) -> dict[str, Any]:
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    corpus_path = directory / "corpus.jsonl"
    stats = _write_jsonl(corpus_path, sample_records(seed))
    manifest = {"schema_version": 1, "kind": "edge_case_sample", "seed": seed, "corpus": stats}
    (directory / "manifest.json").write_text(
        json.dumps(json_safe(manifest), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest


def write_benchmark_corpus(
    directory: str | Path,
    *,
    devices: int = 4000,
    average_length: int = 512,
    seed: int = 20261211,
    null_invalid: bool = False,
) -> dict[str, Any]:
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    corpus_path = directory / f"corpus_{average_length}.jsonl"
    stats = _write_jsonl(
        corpus_path,
        benchmark_records(
            devices=devices,
            average_length=average_length,
            seed=seed,
            null_invalid=null_invalid,
        ),
    )
    manifest = {
        "schema_version": 1,
        "kind": "benchmark_corpus",
        "seed": seed,
        "target_devices": devices,
        "target_average_length": average_length,
        "corpus": stats,
    }
    (directory / f"benchmark_manifest_{average_length}.json").write_text(
        json.dumps(json_safe(manifest), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest
