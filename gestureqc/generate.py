"""Deterministic sample and resource-benchmark corpora."""

from __future__ import annotations

import json
from pathlib import Path
import random
from typing import Any, Sequence

import numpy as np

from .schema import JOINT_COUNT


CLASS_LABELS_ZH = ("你好", "谢谢", "请", "抱歉", "是", "否", "帮助", "等待")


def _prototypes(seed: int, count: int = 8) -> np.ndarray:
    rng = np.random.default_rng(seed)
    base = np.zeros((count, JOINT_COUNT, 2), dtype=np.float64)
    for class_index in range(count):
        angle = 2.0 * np.pi * class_index / count
        joint_angles = np.linspace(-1.1, 1.1, JOINT_COUNT) + angle
        radius = 0.22 + 0.025 * class_index
        base[class_index, :, 0] = radius * np.cos(joint_angles)
        base[class_index, :, 1] = radius * np.sin(joint_angles)
        base[class_index] += rng.normal(0.0, 0.035, size=(JOINT_COUNT, 2))
    return base


def _valid_frames(
    length: int,
    class_index: int,
    base: np.ndarray,
    rng: np.random.Generator,
    valid_start: int,
    valid_end_inclusive: int,
) -> list[list[list[float]]]:
    frames: list[list[list[float]]] = []
    for frame_index in range(length):
        if frame_index < valid_start or frame_index > valid_end_inclusive:
            frames.append(
                [[999.0 + frame_index, -999.0 - frame_index, 0.0] for _ in range(JOINT_COUNT)]
            )
            continue
        phase = 2.0 * np.pi * (frame_index - valid_start) / max(12, valid_end_inclusive - valid_start + 1)
        motion = np.stack(
            (
                0.075 * np.sin(phase + np.linspace(0.0, 1.5, JOINT_COUNT)),
                0.060 * np.cos(phase + np.linspace(0.2, 1.9, JOINT_COUNT)),
            ),
            axis=1,
        )
        coords = base[class_index] + motion + rng.normal(0.0, 0.008, size=(JOINT_COUNT, 2))
        visibility = np.clip(0.94 + rng.normal(0.0, 0.015, size=JOINT_COUNT), 0.5, 1.0)
        frames.append(
            [[float(x), float(y), float(v)] for (x, y), v in zip(coords, visibility)]
        )
    return frames


def sample_records(seed: int = 20261211) -> list[dict[str, Any]]:
    rng = np.random.default_rng(seed)
    base = _prototypes(seed)
    rows: list[dict[str, Any]] = []
    session_names = [f"S-{index:02d}" for index in range(1, 9)]
    lengths = [40, 47, 58, 63, 72, 81, 96, 110, 128, 155, 192, 240, 298, 360]
    for index in range(48):
        class_index = index % 8
        length = lengths[index % len(lengths)]
        head = index % 7
        tail = (index * 3) % 9
        valid_start = head
        valid_end = length - 1 - tail
        if valid_end <= valid_start:
            valid_start, valid_end = 0, length - 1
        rows.append(
            {
                "clip_id": f"CLIP-{index // 4:03d}",
                "session_id": session_names[index % len(session_names)],
                "frames": _valid_frames(length, class_index, base, rng, valid_start, valid_end),
                "valid_start": valid_start,
                "valid_end": valid_end,
                "case": "regular",
            }
        )

    all_invalid_coords = _valid_frames(54, 2, base, rng, 54, 53)
    rows.append(
        {
            "clip_id": "EDGE-ALL-INVALID-RANGE",
            "session_id": "S-90",
            "frames": all_invalid_coords,
            "valid_start": 54,
            "valid_end": 53,
            "case": "all_invalid_range",
        }
    )
    all_invisible = _valid_frames(61, 3, base, rng, 0, 60)
    for frame in all_invisible:
        for point in frame:
            point[2] = 0.0
    rows.append(
        {
            "clip_id": "EDGE-ALL-INVISIBLE",
            "session_id": "S-90",
            "frames": all_invisible,
            "valid_start": 0,
            "valid_end": 60,
            "case": "all_frames_invisible",
        }
    )
    single = _valid_frames(73, 4, base, rng, 31, 31)
    rows.append(
        {
            "clip_id": "EDGE-SINGLE-FRAME",
            "session_id": "S-91",
            "frames": single,
            "valid_start": 31,
            "valid_end": 31,
            "case": "single_valid_frame",
        }
    )

    left_frames = _valid_frames(120, 5, base, rng, 17, 89)
    right_frames = json.loads(json.dumps(left_frames))
    for index in list(range(17)) + list(range(90, 120)):
        right_frames[index] = [[-700.0 - index, 700.0 + index, 0.0] for _ in range(JOINT_COUNT)]
    rows.append(
        {
            "clip_id": "EDGE-BOUNDARY-A",
            "session_id": "S-92",
            "frames": left_frames,
            "valid_start": 17,
            "valid_end": 89,
            "case": "boundary_pair_a",
        }
    )
    rows.append(
        {
            "clip_id": "EDGE-BOUNDARY-B",
            "session_id": "S-92",
            "frames": right_frames,
            "valid_start": 17,
            "valid_end": 89,
            "case": "boundary_pair_b",
        }
    )

    duplicate = {
        "clip_id": "DUP-SAME-SESSION",
        "session_id": "S-93",
        "frames": _valid_frames(88, 6, base, rng, 5, 80),
        "valid_start": 5,
        "valid_end": 80,
        "case": "duplicate_same_session",
    }
    rows.extend([json.loads(json.dumps(duplicate)) for _ in range(3)])
    rows.append(
        {
            "clip_id": "CONFLICT-CROSS-SESSION",
            "session_id": "S-94",
            "frames": _valid_frames(96, 7, base, rng, 4, 90),
            "valid_start": 4,
            "valid_end": 90,
            "case": "conflict_a",
        }
    )
    rows.append(
        {
            "clip_id": "CONFLICT-CROSS-SESSION",
            "session_id": "S-95",
            "frames": _valid_frames(101, 0, base, rng, 6, 94),
            "valid_start": 6,
            "valid_end": 94,
            "case": "conflict_b",
        }
    )
    rows.append(
        {
            "clip_id": "EDGE-MASK",
            "session_id": "S-96",
            "frames": _valid_frames(90, 1, base, rng, 0, 89),
            "valid_mask": [True] * 11 + [False] * 8 + [True] * 15 + [False] * 56,
            "case": "mask_validity",
        }
    )

    random.Random(seed).shuffle(rows)
    return rows


def write_sample_corpus(directory: str | Path, *, seed: int = 20261211) -> dict[str, Any]:
    output = Path(directory)
    output.mkdir(parents=True, exist_ok=True)
    path = output / "corpus.jsonl"
    rows = sample_records(seed=seed)
    with path.open("w", encoding="utf-8") as handle:
        for row in rows:
            handle.write(json.dumps(row, ensure_ascii=False, separators=(",", ":")) + "\n")
    return {
        "path": str(path),
        "records": len(rows),
        "sessions": len({row["session_id"] for row in rows}),
        "seed": seed,
    }


def _benchmark_lengths(count: int, average_length: int, mixed: bool = False) -> np.ndarray:
    if count < 1 or average_length < 40:
        raise ValueError("count must be positive and average_length >= 40")
    lengths = np.full(count, int(average_length), dtype=np.int64)
    if mixed and count >= 40:
        short_count = max(10, count // 500)
        long_count = short_count
        short_length = 40
        long_length = 1200
        positions = np.linspace(0, count - 1, 2 * short_count, dtype=np.int64)
        lengths[positions[:short_count]] = short_length
        lengths[positions[short_count:]] = long_length
        delta = int(lengths.sum() - count * average_length)
        adjustable = np.where((lengths != short_length) & (lengths != long_length))[0]
        if adjustable.size:
            base_delta, remainder = divmod(abs(delta), adjustable.size)
            sign = -1 if delta > 0 else 1
            lengths[adjustable] += sign * base_delta
            lengths[adjustable[:remainder]] += sign
    else:
        delta = count * average_length - int(lengths.sum())
        lengths[-1] += delta
    lengths = np.clip(lengths, 40, 1200)
    difference = count * average_length - int(lengths.sum())
    if difference:
        candidates = np.where(lengths < 1200)[0] if difference > 0 else np.where(lengths > 40)[0]
        while difference and candidates.size:
            step = 1 if difference > 0 else -1
            for index in candidates:
                if difference == 0:
                    break
                candidate = int(lengths[index]) + step
                if 40 <= candidate <= 1200:
                    lengths[index] = candidate
                    difference -= step
        if difference:
            raise ValueError("cannot construct exact benchmark average within length bounds")
    return lengths


def write_benchmark_corpus(
    path: str | Path,
    *,
    records: int = 1500,
    average_length: int = 120,
    seed: int = 20261211,
    mixed: bool = False,
) -> dict[str, Any]:
    output = Path(path)
    output.parent.mkdir(parents=True, exist_ok=True)
    rng = np.random.default_rng(seed)
    base = _prototypes(seed)
    lengths = _benchmark_lengths(records, average_length, mixed=mixed)
    total_frames = int(lengths.sum())
    frames = np.empty((total_frames, JOINT_COUNT, 3), dtype=np.float32)
    valid_start = np.zeros(records, dtype=np.int64)
    valid_end = np.zeros(records, dtype=np.int64)
    offsets = np.concatenate(([0], np.cumsum(lengths))).astype(np.int64)
    clip_ids = np.asarray([f"BENCH-{index:06d}" for index in range(records)])
    session_ids = np.asarray([f"SESSION-{index % max(1, records // 200):04d}" for index in range(records)])
    class_indices = rng.integers(0, len(base), size=records)
    for index, length in enumerate(lengths.tolist()):
        left, right = int(offsets[index]), int(offsets[index + 1])
        class_index = int(class_indices[index])
        head = int(rng.integers(0, 6))
        tail = int(rng.integers(0, 6))
        end = max(head, length - 1 - tail)
        if index < 3:
            head, end = length, length - 1
        elif index < 6:
            head = length // 2
            end = head
        phases = np.linspace(0.0, 4.0 * np.pi, length)
        motion = np.stack(
            (
                0.075 * np.sin(phases[:, None] + np.linspace(0.0, 1.5, JOINT_COUNT)[None, :]),
                0.060 * np.cos(phases[:, None] + np.linspace(0.2, 1.9, JOINT_COUNT)[None, :]),
            ),
            axis=2,
        )
        block = np.empty((length, JOINT_COUNT, 3), dtype=np.float32)
        block[:, :, :2] = base[class_index][None, :, :] + motion
        block[:, :, :2] += rng.normal(0.0, 0.008, size=(length, JOINT_COUNT, 2)).astype(np.float32)
        block[:, :, 2] = np.clip(
            0.95 + rng.normal(0.0, 0.015, size=(length, JOINT_COUNT)),
            0.5,
            1.0,
        ).astype(np.float32)
        if head > 0:
            block[: min(head, length), :, :2] = 999.0
            block[: min(head, length), :, 2] = 0.0
        if end + 1 < length:
            block[end + 1 :, :, :2] = -999.0
            block[end + 1 :, :, 2] = 0.0
        frames[left:right] = block
        valid_start[index] = head
        valid_end[index] = end
    np.savez(
        output,
        frames=frames,
        offsets=offsets,
        lengths=lengths,
        clip_ids=clip_ids,
        session_ids=session_ids,
        valid_start=valid_start,
        valid_end=valid_end,
    )
    return {
        "path": str(output),
        "records": records,
        "average_length": float(lengths.mean()),
        "total_frames": total_frames,
        "minimum_length": int(lengths.min()),
        "maximum_length": int(lengths.max()),
        "length_ratio": float(lengths.max() / lengths.min()),
        "seed": seed,
        "mixed": mixed,
    }
