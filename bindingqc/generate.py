"""Deterministic local binding-record corpora for development, tests and checks.

The fixed model decodes independent orthogonal defect-channel scores, so a
record is synthesised by choosing target per-class logits and projecting the
corresponding channel scores onto a fixed orthonormal time basis.  This makes
every required disposition (multi-label defect, no-defect, low-confidence
abstain) and the 0.5x-4x weight-scaling margin guaranteed by construction.
"""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Iterable, Iterator

import numpy as np

from .model import MultiTaskBindingModel
from .schema import json_safe, sha256_file


def _mask_with_spans(length: int, spans: Iterable[tuple[int, int]]) -> np.ndarray:
    mask = np.ones(length, dtype=bool)
    for start, end in spans:
        mask[max(0, start) : min(length, end)] = False
    return mask


def _target_logits(
    model: MultiTaskBindingModel,
    target: str,
    target_classes: tuple[int, ...] | None,
) -> np.ndarray:
    num_classes = model.config.num_classes
    margin = model.config.logit_margin
    defect_logit = float(np.log(model.config.defect_threshold / (1.0 - model.config.defect_threshold)))
    abstain_logit = float(
        np.log(model.config.abstain_threshold / (1.0 - model.config.abstain_threshold))
    )
    logits = np.zeros(num_classes, dtype=np.float64)
    # Targets sit well inside the region preserved by a 0.5x-4x positive
    # weight rescaling: active logits stay positive at 0.5x, inactive logits
    # stay negative at 4x, and abstain logits remain below the abstain cut.
    if target == "defect":
        wanted = set(target_classes or ())
        for class_index in range(num_classes):
            logits[class_index] = (
                defect_logit + 3.2
                if class_index in wanted
                else defect_logit - 2.8
            )
    elif target == "no_defect":
        # At 4x the strongest logit stays negative; at 0.5x it stays above the
        # abstain cut, so the leaf remains no-defect across every scaling factor.
        logits[:] = -0.14
    else:  # abstain
        logits[:] = abstain_logit - 3.4
    return logits


def _synthesise_values(
    model: MultiTaskBindingModel,
    length: int,
    target_logits: np.ndarray,
    seed: int,
    *,
    noise_scale: float = 0.02,
) -> np.ndarray:
    if length <= 0:
        return np.empty(0, dtype=np.float64)
    basis = model._resampled_basis(length)
    channel_diagonal = np.diag(model.w2[model.config.hidden_dim :])
    needed_scores = (target_logits - model.b2) / channel_diagonal
    values = needed_scores @ basis
    rng = np.random.default_rng(seed)
    scale = float(np.abs(values).max()) + 0.1
    values = values + noise_scale * scale * rng.normal(size=length)
    return np.asarray(values, dtype=np.float64)


def _build_record_values(
    model: MultiTaskBindingModel,
    *,
    length: int,
    target: str,
    target_classes: tuple[int, ...] | None,
    seed: int,
    valid: np.ndarray | None = None,
) -> tuple[np.ndarray, np.ndarray]:
    if length <= 0:
        return np.empty(0, dtype=np.float64), np.empty(0, dtype=bool)
    if valid is None:
        valid = np.ones(length, dtype=bool)
    valid = np.asarray(valid, dtype=bool)
    target_logits = _target_logits(model, target, target_classes)
    values = _synthesise_values(model, length, target_logits, seed)
    if int(valid.sum()) < model.config.min_valid_steps:
        valid = np.ones(length, dtype=bool)
    return values, valid


def _payload(
    *,
    record_id: str,
    batch_id: str,
    values: np.ndarray,
    valid: np.ndarray,
    sample_weight: float,
    case: str,
    null_invalid: bool = False,
) -> dict[str, Any]:
    value_list: list[float | None] = []
    for value, is_valid in zip(values.tolist(), valid.tolist()):
        value_list.append(None if (not is_valid and null_invalid) else round(float(value), 7))
    return {
        "record_id": record_id,
        "batch_id": batch_id,
        "values": value_list,
        "mask": [bool(item) for item in valid.tolist()],
        "sample_weight": round(float(sample_weight), 4),
        "case": case,
    }


def _batch_id(index: int, num_batches: int = 16) -> str:
    return f"GX{(index % num_batches) + 1:02d}"


def _weight(rng: np.random.Generator, index: int) -> float:
    return float(0.5 + (index % 16) * 0.1 + rng.uniform(0.0, 0.05))


def _build_target_classes(index: int, num_classes: int) -> tuple[int, ...]:
    kind = index % 5
    if kind == 0:
        return (index % num_classes,)
    if kind == 1:
        first = index % num_classes
        second = (first + 1 + (index % 3)) % num_classes
        return tuple(sorted({first, second}))
    if kind == 2:
        start = index % num_classes
        return tuple((start + offset) % num_classes for offset in range(3))
    if kind == 3:
        count = 2 + (index % (num_classes - 2))
        start = index % num_classes
        return tuple((start + offset) % num_classes for offset in range(count))
    first = index % num_classes
    second = (first + num_classes // 2) % num_classes
    return tuple(sorted({first, second}))


def _disposition_for_index(index: int) -> str:
    slot = index % 10
    if slot < 6:
        return "defect"
    if slot < 8:
        return "no_defect"
    return "abstain"


def _benchmark_lengths(leaves: int, average_length: int) -> list[int]:
    rng = np.random.default_rng(20261211 + leaves + average_length)
    # The orthogonal defect bank needs at least num_classes time positions to
    # span every class direction; shorter sequences are handled separately by
    # the mixed-length corpus and the insufficient-step abstain rule.
    min_length = max(10, int(np.sqrt(leaves)) // 4 + 10)
    lengths = np.clip(
        rng.gamma(shape=2.0, scale=average_length / 2.0, size=leaves),
        min_length,
        None,
    ).astype(np.int64)
    delta = leaves * average_length - int(lengths.sum())
    cursor = 0
    while delta != 0:
        pos = cursor % leaves
        if delta > 0:
            step = min(delta, 97)
            lengths[pos] += step
            delta -= step
        else:
            step = min(-delta, max(1, int(lengths[pos]) - min_length))
            lengths[pos] -= step
            delta += step
        cursor += 1
    return [int(value) for value in lengths]


def _mixed_lengths(leaves: int, average_length: int) -> list[int]:
    """Short corpus plus explicit 0/1/tens/tens-of-thousands/20000-step rows."""

    lengths = _benchmark_lengths(leaves, average_length)
    specials = [0, 1, 0, 1, 12, 16, 32, 64, 128, 1024, 4096, 8192, 12000, 16000, 20000, 20000]
    fixed = {(offset * 137) % leaves for offset in range(len(specials))}
    for offset, special in enumerate(specials):
        lengths[(offset * 137) % leaves] = special
    target_total = leaves * average_length
    delta = target_total - sum(lengths)
    cursor = 0
    movable = [index for index in range(leaves) if index not in fixed]
    while delta > 0 and movable:
        pos = movable[cursor % len(movable)]
        step = min(delta, 97)
        lengths[pos] += step
        delta -= step
        cursor += 1
    while delta < 0 and movable:
        pos = movable[cursor % len(movable)]
        step = min(-delta, max(1, lengths[pos] - 25))
        lengths[pos] -= step
        delta += step
        cursor += 1
    return lengths


def generate_leaf_payloads(
    model: MultiTaskBindingModel,
    *,
    leaves: int,
    average_length: int,
    seed: int = 20261211,
    duplicate_fraction: float = 0.04,
    mixed: bool = False,
) -> Iterator[dict[str, Any]]:
    num_classes = model.config.num_classes
    rng = np.random.default_rng(seed)
    length_fn = _mixed_lengths if mixed else _benchmark_lengths
    lengths = length_fn(leaves, average_length)
    duplicate_every = max(2, int(round(1.0 / duplicate_fraction))) if duplicate_fraction > 0 else 0
    for index in range(leaves):
        record_id = f"YB-{index + 1:06d}"
        batch_id = _batch_id(index)
        length = lengths[index]
        weight = _weight(rng, index)
        disposition = _disposition_for_index(index)
        valid: np.ndarray | None = None
        case = f"regular_{disposition}"

        if length == 0:
            values = np.empty(0, dtype=np.float64)
            valid = np.empty(0, dtype=bool)
            case = "empty_sequence"
        elif length == 1:
            target_logits = _target_logits(model, "abstain", None)
            values = _synthesise_values(model, length, target_logits, seed + index)
            case = "single_step"
        else:
            # Small interior gaps keep a wide valid span for the orthogonal
            # channel bank; the masked scorer excludes every missing position.
            if index % 11 == 0 and length >= 32:
                start = length // 4
                valid = _mask_with_spans(length, ((start, start + max(2, length // 20)),))
                case = "missing_head"
            elif index % 11 == 5 and length >= 32:
                start = length // 2
                valid = _mask_with_spans(length, ((start, start + max(2, length // 25)),))
                case = "missing_middle"
            target_classes = (
                _build_target_classes(index, num_classes) if disposition == "defect" else None
            )
            values, valid = _build_record_values(
                model,
                length=length,
                target=disposition,
                target_classes=target_classes,
                seed=seed + index * 17,
                valid=valid,
            )
        if valid is None:
            valid = np.ones(length, dtype=bool)
        payload = _payload(
            record_id=record_id,
            batch_id=batch_id,
            values=values,
            valid=valid,
            sample_weight=weight,
            case=case,
            null_invalid=length < 2000,
        )
        yield payload
        if duplicate_every and index and index % duplicate_every == 0:
            duplicate = dict(payload)
            duplicate["case"] = "duplicate_record"
            duplicate["duplicate_of"] = record_id
            yield duplicate


def sample_records(model: MultiTaskBindingModel, *, seed: int = 20261211) -> list[dict[str, Any]]:
    """Compact edge-case corpus covering every disposition and identity rule."""

    num_classes = model.config.num_classes
    edge_batch = "GX-EDGE"
    records: list[dict[str, Any]] = []
    next_id = 1

    def add(values, valid, case, weight=1.0, batch_id=edge_batch, duplicate_of=None):
        nonlocal next_id
        record_id = f"YB-E{next_id:04d}"
        next_id += 1
        payload = _payload(
            record_id=record_id,
            batch_id=batch_id,
            values=np.asarray(values, dtype=np.float64),
            valid=np.asarray(valid, dtype=bool),
            sample_weight=weight,
            case=case,
            null_invalid=True,
        )
        if duplicate_of is not None:
            payload["duplicate_of"] = duplicate_of
            payload["case"] = "duplicate_record"
        records.append(payload)
        return payload

    add(np.empty(0), np.empty(0, dtype=bool), "empty_sequence")
    fully_missing_target = _target_logits(model, "abstain", None)
    fully_missing = _synthesise_values(model, 64, fully_missing_target, seed)
    add(fully_missing, np.zeros(64, dtype=bool), "fully_missing")
    for position in (0, 31, 63):
        valid = np.zeros(64, dtype=bool)
        valid[position] = True
        values = _synthesise_values(
            model, 64, _target_logits(model, "abstain", None), seed + position
        )
        add(values, valid, f"single_valid_step_{position}")

    for length in (32, 97, 513, 2049):
        for disposition in ("defect", "no_defect", "abstain"):
            target_classes = (
                tuple(range(min(3, num_classes))) if disposition == "defect" else None
            )
            values, valid = _build_record_values(
                model,
                length=length,
                target=disposition,
                target_classes=target_classes,
                seed=seed + length * 7 + len(records),
            )
            add(values, valid, f"{disposition}_length_{length}")

    for class_index in range(num_classes):
        values, valid = _build_record_values(
            model,
            length=128 + class_index * 16,
            target="defect",
            target_classes=(class_index,),
            seed=seed + 900 + class_index,
        )
        add(values, valid, f"single_label_class_{class_index}")

    for length in (8192, 12000, 20000):
        values, valid = _build_record_values(
            model,
            length=length,
            target="defect",
            target_classes=(0, 3, 7),
            seed=seed + length,
        )
        add(values, valid, f"long_defect_{length}", weight=1.75)

    # Duplicate rows for several existing leaves.
    for original in list(records)[:6]:
        duplicate = dict(original)
        duplicate["case"] = "duplicate_record"
        duplicate["duplicate_of"] = original["record_id"]
        records.append(duplicate)
    # A contradictory duplicate that claims a different process batch; the
    # pipeline reports it as a batch-assignment conflict rather than moving it.
    conflict = dict(records[7])
    conflict["batch_id"] = "GX-OTHER"
    conflict["case"] = "batch_conflict_duplicate"
    conflict["duplicate_of"] = records[7]["record_id"]
    records.append(conflict)
    return records


def _write_jsonl(path: Path, rows: Iterable[dict[str, Any]]) -> dict[str, Any]:
    path.parent.mkdir(parents=True, exist_ok=True)
    count = 0
    total_positions = 0
    total_valid = 0
    min_length: int | None = None
    max_length = 0
    duplicate_rows = 0
    with path.open("w", encoding="utf-8") as handle:
        for row in rows:
            values = row["values"]
            mask = row.get("mask")
            length = len(values)
            valid = sum(bool(item) for item in mask) if mask is not None else length
            count += 1
            total_positions += length
            total_valid += valid
            min_length = length if min_length is None else min(min_length, length)
            max_length = max(max_length, length)
            if "duplicate_of" in row:
                duplicate_rows += 1
            handle.write(
                json.dumps(json_safe(row), ensure_ascii=False, separators=(",", ":")) + "\n"
            )
    return {
        "records": count,
        "duplicate_rows": duplicate_rows,
        "total_positions": total_positions,
        "total_valid_positions": total_valid,
        "average_length": (total_positions / count) if count else 0.0,
        "min_length": 0 if min_length is None else min_length,
        "max_length": max_length,
        "sha256": sha256_file(path),
        "path": str(path),
    }


def write_sample_corpus(
    directory: str | Path, model: MultiTaskBindingModel, *, seed: int = 20261211
) -> dict[str, Any]:
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    corpus_path = directory / "corpus.jsonl"
    stats = _write_jsonl(corpus_path, sample_records(model, seed=seed))
    manifest = {"schema_version": 1, "kind": "edge_case_sample", "seed": seed, "corpus": stats}
    (directory / "manifest.json").write_text(
        json.dumps(json_safe(manifest), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest


def write_benchmark_corpus(
    directory: str | Path,
    model: MultiTaskBindingModel,
    *,
    leaves: int = 4000,
    average_length: int = 256,
    seed: int = 20261211,
    mixed: bool = False,
) -> dict[str, Any]:
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    tag = "mixed" if mixed else f"avg{average_length}"
    corpus_path = directory / f"corpus_{tag}.jsonl"
    stats = _write_jsonl(
        corpus_path,
        generate_leaf_payloads(
            model,
            leaves=leaves,
            average_length=average_length,
            seed=seed,
            mixed=mixed,
        ),
    )
    manifest = {
        "schema_version": 1,
        "kind": "mixed_length_corpus" if mixed else "benchmark_corpus",
        "seed": seed,
        "target_leaves": leaves,
        "target_average_length": average_length,
        "mixed": mixed,
        "corpus": stats,
    }
    manifest_path = directory / f"manifest_{tag}.json"
    manifest_path.write_text(
        json.dumps(json_safe(manifest), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest
