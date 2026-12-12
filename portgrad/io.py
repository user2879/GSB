"""Batch manifest and NPZ input loading."""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path

import numpy as np


@dataclass(frozen=True)
class BatchSpec:
    batch_id: str
    path: Path
    window_count: int | None = None


@dataclass
class BatchData:
    batch_id: str
    cable_ids: np.ndarray
    window_ids: np.ndarray
    record_ids: np.ndarray
    labels: np.ndarray
    offsets: np.ndarray
    embedding_indices: np.ndarray
    tensions: np.ndarray
    mask: np.ndarray

    @property
    def window_count(self) -> int:
        return int(self.cable_ids.size)


def _read_manifest(path: Path) -> list[BatchSpec]:
    with path.open() as fh:
        document = json.load(fh)
    entries = document.get("batches", document.get("batch_files"))
    if entries is None:
        raise ValueError(f"manifest {path} has no batches list")
    base = path.parent
    specs = []
    for position, entry in enumerate(entries):
        if isinstance(entry, str):
            batch_id = f"B{position:04d}"
            relative = entry
            count = None
        else:
            batch_id = str(entry["batch_id"])
            relative = entry["path"]
            count = entry.get("window_count")
        batch_path = Path(relative)
        if not batch_path.is_absolute():
            batch_path = base / batch_path
        specs.append(BatchSpec(batch_id, batch_path,
                               None if count is None else int(count)))
    return specs


def discover_batches(path: str | Path) -> list[BatchSpec]:
    source = Path(path)
    if source.is_file() and source.suffix == ".json":
        return _read_manifest(source)
    if source.is_file() and source.suffix == ".npz":
        return [BatchSpec("B0000", source)]
    if source.is_dir():
        for name in ("manifest.json", "batches.json"):
            candidate = source / name
            if candidate.exists():
                return _read_manifest(candidate)
        files = sorted(source.glob("*.npz"))
        if files:
            return [BatchSpec(path.stem, path) for path in files]
    raise FileNotFoundError(f"no batch manifest or NPZ input at {source}")


def load_batch(spec: BatchSpec) -> BatchData:
    with np.load(spec.path, allow_pickle=False) as archive:
        required = ("cable_ids", "window_ids", "offsets",
                    "embedding_indices", "tensions", "mask")
        missing = [name for name in required if name not in archive]
        if missing:
            raise ValueError(f"{spec.path} missing fields: {missing}")
        cable_ids = np.asarray(archive["cable_ids"], dtype=np.int64)
        window_ids = np.asarray(archive["window_ids"], dtype=np.int64)
        offsets = np.asarray(archive["offsets"], dtype=np.int64)
        embedding_indices = np.asarray(archive["embedding_indices"],
                                       dtype=np.int64)
        tensions = np.asarray(archive["tensions"], dtype=np.float64)
        mask = np.asarray(archive["mask"], dtype=bool)
        if "record_ids" in archive:
            record_ids = np.asarray(archive["record_ids"], dtype=np.int64)
        else:
            record_ids = np.arange(cable_ids.size, dtype=np.int64)
        if "labels" in archive:
            labels = np.asarray(archive["labels"], dtype=np.int64)
        else:
            labels = np.full(cable_ids.size, -1, dtype=np.int64)

    n = int(cable_ids.size)
    if window_ids.size != n or record_ids.size != n or labels.size != n:
        raise ValueError(f"{spec.path} per-window arrays have unequal lengths")
    if offsets.shape != (n + 1,):
        raise ValueError(f"{spec.path} offsets must have N+1 entries")
    total_points = int(offsets[-1]) if offsets.size else 0
    if embedding_indices.size != total_points or tensions.size != total_points \
            or mask.size != total_points:
        raise ValueError(f"{spec.path} point arrays do not match offsets[-1]")
    if spec.window_count is not None and int(spec.window_count) != n:
        raise ValueError(f"{spec.path} window_count mismatch")
    return BatchData(spec.batch_id, cable_ids, window_ids, record_ids,
                     labels, offsets, embedding_indices, tensions, mask)
