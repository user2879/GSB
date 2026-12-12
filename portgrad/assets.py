"""Deterministic fixed-model and synthetic tension-batch asset builder."""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path

import numpy as np

from .model import FrozenModel


@dataclass
class Payload:
    window_id: int
    cable_id: int
    label: int
    indices: np.ndarray
    tensions: np.ndarray
    mask: np.ndarray


SMALL_CONFIG = {
    "normal_windows": 1040,
    "hot_windows": 840,
    "normal_cables": 18,
    "length_low": 16,
    "length_high": 128,
    "empty_windows": 8,
    "single_windows": 8,
    "nonfinite_windows": 3,
    "zero_length_windows": 2,
    "missing_cable_windows": 2,
    "duplicates": 48,
    "max_batch_windows": 240,
    "batch_mode": "many",
}

LARGE_CONFIG = {
    "normal_windows": 3940,
    "hot_windows": 1600,
    "normal_cables": 20,
    "length_low": 16,
    "length_high": 512,
    "empty_windows": 8,
    "single_windows": 8,
    "nonfinite_windows": 3,
    "zero_length_windows": 2,
    "missing_cable_windows": 2,
    "duplicates": 37,
    "max_batch_windows": 4000,
    "batch_mode": "two",
}


def build_model(path: str | Path) -> FrozenModel:
    path = Path(path)
    rng = np.random.default_rng(20261212)
    vocab, dim, states = 521, 4, 4
    embedding = rng.normal(0.0, 0.32, size=(vocab, dim))
    projection = rng.normal(0.0, 0.65 / np.sqrt(dim), size=(dim, states))
    bias = rng.normal(0.0, 0.05, size=states)
    path.parent.mkdir(parents=True, exist_ok=True)
    np.savez(path, embedding=embedding, projection=projection, bias=bias,
             format=np.asarray("fixed-tension-embedding-v1"))
    return FrozenModel(embedding, projection, bias)


def _cables(count: int, rng: np.random.Generator) -> list[int]:
    base = np.arange(100, 100 + 17 * count, 17, dtype=np.int64)
    base = base + rng.integers(0, 7, size=count)
    while len(set(int(v) for v in base)) != count:
        base = base + 1
    return [int(v) for v in base]


def _allocate_normal_counts(total: int, hot: int, cables: list[int],
                            rng: np.random.Generator) -> dict[int, int]:
    if total < hot + 3 + len(cables) - 2:
        raise ValueError("normal-window budget too small for cable mix")
    allocation = {cable: 0 for cable in cables}
    allocation[cables[0]] = hot
    allocation[cables[1]] = 3
    remaining = total - hot - 3
    rest = cables[2:]
    weights = rng.uniform(0.6, 1.4, size=len(rest))
    weights /= weights.sum()
    raw = weights * remaining
    for cable, value in zip(rest, raw):
        allocation[cable] = int(np.floor(value))
    left = total - sum(allocation.values())
    for position in range(left):
        allocation[rest[position % len(rest)]] += 1
    return allocation


def _choose_length(rng: np.random.Generator, low: int, high: int) -> int:
    if low == 16 and high == 512:
        draw = rng.random()
        if draw < 0.94:
            return int(rng.integers(16, 41))
        if draw < 0.98:
            return int(rng.integers(97, 257))
        return int(rng.integers(257, 513))
    return int(rng.integers(low, high + 1))


def _normal_payload(rng: np.random.Generator, model: FrozenModel,
                    window_id: int, cable_id: int, length: int,
                    high_invalid: bool = False) -> Payload:
    indices = rng.integers(0, model.vocab_size, size=length, dtype=np.int64)
    centers = 0.35 * np.sin(indices.astype(np.float64) * 0.071)
    tensions = rng.normal(centers, 0.85, size=length)
    mask = rng.random(length) < rng.uniform(0.72, 0.99)
    if high_invalid:
        mask[:] = False
        keep = rng.choice(length, size=min(3, length), replace=False)
        mask[keep] = True
    else:
        true_positions = np.flatnonzero(mask)
        if true_positions.size < 2:
            fill = rng.choice(length, size=2, replace=False)
            mask[fill] = True
    label = int((cable_id * 3 + window_id) % model.state_count)
    return Payload(window_id, cable_id, label, indices, tensions, mask)


def _anomaly_payloads(rng: np.random.Generator, model: FrozenModel,
                      cables: list[int], config: dict,
                      next_id: int) -> list[Payload]:
    payloads = []
    length = 64
    for _ in range(config["empty_windows"]):
        cable = int(rng.choice(cables))
        payload = _normal_payload(rng, model, next_id, cable, length)
        payload.mask[:] = False
        payloads.append(payload)
        next_id += 1
    for _ in range(config["single_windows"]):
        cable = int(rng.choice(cables))
        payload = _normal_payload(rng, model, next_id, cable, length)
        payload.mask[:] = False
        payload.mask[int(rng.integers(0, length))] = True
        payloads.append(payload)
        next_id += 1
    for _ in range(config["nonfinite_windows"]):
        cable = int(rng.choice(cables))
        payload = _normal_payload(rng, model, next_id, cable, length)
        candidates = np.flatnonzero(payload.mask)
        payload.tensions[int(candidates[0])] = np.nan
        payloads.append(payload)
        next_id += 1
    for _ in range(config["zero_length_windows"]):
        cable = int(rng.choice(cables))
        payloads.append(Payload(
            next_id, cable, next_id % model.state_count,
            np.empty(0, dtype=np.int64), np.empty(0, dtype=np.float64),
            np.empty(0, dtype=bool)))
        next_id += 1
    for _ in range(config["missing_cable_windows"]):
        payloads.append(_normal_payload(rng, model, next_id, -1, 48))
        next_id += 1
    return payloads


def _partition(total: int, config: dict,
               rng: np.random.Generator) -> list[int]:
    if config["batch_mode"] == "two":
        first = total // 2
        return [first, total - first]
    sizes = []
    remaining = total
    while remaining:
        if remaining <= config["max_batch_windows"]:
            if remaining < 16 and sizes:
                sizes[-1] += remaining
                break
            sizes.append(remaining)
            break
        candidate = int(rng.integers(48, min(181,
                                             config["max_batch_windows"] + 1)))
        if remaining - candidate < 16:
            candidate = remaining - 16
        sizes.append(candidate)
        remaining -= candidate
    if any(size < 16 or size > config["max_batch_windows"] for size in sizes):
        raise RuntimeError(f"invalid synthetic batch sizes: {sizes}")
    return sizes


def _add_cross_batch_duplicates(batches: list[list[Payload]],
                                count: int, max_size: int,
                                rng: np.random.Generator) -> None:
    if count <= 0:
        return
    origin_batch: dict[int, int] = {}
    for batch_index, batch in enumerate(batches):
        for payload in batch:
            origin_batch.setdefault(payload.window_id, batch_index)
    added = 0
    attempts = 0
    while added < count and attempts < count * 1000:
        attempts += 1
        target = int(rng.integers(1, len(batches)))
        if len(batches[target]) >= max_size:
            continue
        candidates = [payload for payload in batches[target - 1]
                      if origin_batch[payload.window_id] < target]
        if not candidates:
            earlier = [batch for batch in batches[:target] if batch]
            if not earlier:
                continue
            candidates = earlier[int(rng.integers(0, len(earlier)))]
        payload = candidates[int(rng.integers(0, len(candidates)))]
        batches[target].append(payload)
        added += 1
    if added != count:
        raise RuntimeError(f"could only place {added}/{count} duplicate windows")


def _write_batch(path: Path, batch_id: str, payloads: list[Payload],
                 next_record_id: int) -> tuple[dict, int]:
    lengths = np.fromiter((p.tensions.size for p in payloads), dtype=np.int64,
                          count=len(payloads))
    offsets = np.empty(len(payloads) + 1, dtype=np.int64)
    offsets[0] = 0
    np.cumsum(lengths, out=offsets[1:])
    total = int(offsets[-1])
    cable_ids = np.fromiter((p.cable_id for p in payloads), dtype=np.int64,
                            count=len(payloads))
    window_ids = np.fromiter((p.window_id for p in payloads), dtype=np.int64,
                             count=len(payloads))
    labels = np.fromiter((p.label for p in payloads), dtype=np.int64,
                         count=len(payloads))
    record_ids = np.arange(next_record_id, next_record_id + len(payloads),
                           dtype=np.int64)
    indices = np.empty(total, dtype=np.int32)
    tensions = np.empty(total, dtype=np.float64)
    mask = np.empty(total, dtype=bool)
    for position, payload in enumerate(payloads):
        start = int(offsets[position])
        end = int(offsets[position + 1])
        indices[start:end] = payload.indices.astype(np.int32, copy=False)
        tensions[start:end] = payload.tensions
        mask[start:end] = payload.mask
    path.parent.mkdir(parents=True, exist_ok=True)
    np.savez(path, cable_ids=cable_ids, window_ids=window_ids,
             record_ids=record_ids, labels=labels, offsets=offsets,
             embedding_indices=indices, tensions=tensions, mask=mask)
    entry = {
        "batch_id": batch_id,
        "path": str(path.name),
        "window_count": len(payloads),
    }
    return entry, next_record_id + len(payloads)


def build_profile(path: str | Path, model: FrozenModel, config: dict,
                  seed: int) -> None:
    path = Path(path)
    rng = np.random.default_rng(seed)
    cables = _cables(config["normal_cables"], rng)
    allocation = _allocate_normal_counts(
        config["normal_windows"], config["hot_windows"], cables, rng)
    unique: list[Payload] = []
    next_id = 9_000_000 + seed * 100_000
    normal_position = 0
    for cable in cables:
        for _ in range(allocation[cable]):
            length = _choose_length(rng, config["length_low"],
                                    config["length_high"])
            if normal_position == 0:
                length = config["length_low"]
            elif normal_position == 1:
                length = config["length_high"]
            high_invalid = normal_position < 14
            unique.append(_normal_payload(rng, model, next_id, cable, length,
                                          high_invalid=high_invalid))
            next_id += 1
            normal_position += 1
    unique.extend(_anomaly_payloads(rng, model, cables, config, next_id))
    rng.shuffle(unique)
    sizes = _partition(len(unique), config, rng)
    batches = []
    cursor = 0
    for size in sizes:
        batches.append(unique[cursor:cursor + size])
        cursor += size
    _add_cross_batch_duplicates(batches, config["duplicates"],
                                config["max_batch_windows"], rng)

    path.mkdir(parents=True, exist_ok=True)
    entries = []
    record_id = 0
    for batch_index, payloads in enumerate(batches):
        batch_id = f"SHIFT-{seed}-{batch_index:03d}"
        npz_name = f"batch_{batch_index:04d}.npz"
        entry, record_id = _write_batch(path / npz_name, batch_id, payloads,
                                        record_id)
        entries.append(entry)
    manifest = {
        "format": "tension-embedding-batch-v1",
        "seed": seed,
        "model": "frozen embedding discriminator",
        "arrival_semantics": "first occurrence by manifest and window order",
        "batches": entries,
    }
    with (path / "manifest.json").open("w") as fh:
        json.dump(manifest, fh, indent=2)
