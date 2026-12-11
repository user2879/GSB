from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Iterable

import numpy as np

from .io import atomic_write_json, canonical_json
from .tokenizer import Tokenizer


DEFAULT_CONFIG: dict[str, Any] = {
    "embedding_dim": 16,
    "hidden_dim": 24,
    "seed": 20261211,
    "init_distribution": "normal",
    "init_std": 0.02,
    "new_word_learning_rate": 1.0,
    "sequence_scale": 1.0,
    "frequency_dim": 8,
    "frequency_vocab": ["daily", "weekly", "biweekly", "monthly", "__default__"],
    "tokenizer": {"mode": "auto", "lowercase": False},
    "dtype": "float32",
}


def _word_list(prefix: str, count: int, width: int = 4) -> list[str]:
    return [f"{prefix}_{index:0{width}d}" for index in range(count)]


def deterministic_matrix(rows: int, dim: int, seed: int, std: float = 0.02) -> np.ndarray:
    rng = np.random.Generator(np.random.PCG64(seed))
    return rng.normal(0.0, std, size=(rows, dim)).astype(np.float32)


def write_archive(
    path: str | Path,
    vocab: list[str],
    dim: int,
    *,
    seed: int,
    config: dict[str, Any] | None = None,
) -> Path:
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    embeddings = deterministic_matrix(len(vocab), dim, seed)
    payload: dict[str, Any] = {
        "vocab": np.asarray(vocab, dtype=str),
        "embeddings": embeddings,
        "old_vocab_size": np.asarray([len(vocab)], dtype=np.int64),
    }
    if config is not None:
        payload["config_json"] = np.asarray(canonical_json(config), dtype=str)
    with open(target, "wb") as handle:
        np.savez(handle, **payload)
    atomic_write_json(target.with_name(target.stem + ".manifest.json"), {
        "schema": "rootembed.archive/1",
        "vocab_size": len(vocab),
        "embedding_dim": dim,
        "seed": seed,
    })
    return target


def _sequence(rng: np.random.Generator, length: int, base: float, trend: float) -> list[float]:
    index = np.arange(length, dtype=np.float64)
    wave = np.sin(index * 0.071 + base) * 0.15
    values = base + trend * index / max(1, length - 1) + wave + rng.normal(0.0, 0.03, size=length)
    return [round(float(value), 6) for value in values]


def _normal_row(
    plant: int,
    batch: str,
    tokens: list[str],
    *,
    rng: np.random.Generator,
    length: int = 48,
    frequency: str = "weekly",
    sample_id: str | None = None,
    description: str | None = None,
) -> dict[str, Any]:
    return {
        "sample_id": sample_id or f"P{plant:05d}-{batch}-R0",
        "plant_id": f"PLANT-{plant:05d}",
        "observation_batch": batch,
        "frequency_tag": frequency,
        "growth": _sequence(rng, length, 0.6 + (plant % 13) * 0.03, 0.2),
        "description": description if description is not None else " ".join(tokens),
    }


def generate_sample_set(root: str | Path) -> dict[str, Any]:
    root_path = Path(root)
    model_dir = root_path / "model"
    sample_dir = root_path / "data" / "sample"
    model_dir.mkdir(parents=True, exist_ok=True)
    sample_dir.mkdir(parents=True, exist_ok=True)
    old_vocab = _word_list("old", 40)
    new_a = _word_list("newa", 20)
    new_b = _word_list("newb", 20)
    final_vocab = old_vocab + new_a + new_b
    config = dict(DEFAULT_CONFIG)
    atomic_write_json(model_dir / "model_config.json", config)
    write_archive(
        model_dir / "old_embeddings.npz",
        old_vocab,
        int(config["embedding_dim"]),
        seed=int(config["seed"]),
        config=config,
    )
    atomic_write_json(model_dir / "vocab_old.json", old_vocab)
    atomic_write_json(sample_dir / "vocab_after_stage_a.json", old_vocab + new_a)
    atomic_write_json(sample_dir / "vocab_final.json", final_vocab)

    rng = np.random.Generator(np.random.PCG64(99173))
    a: list[dict[str, Any]] = []
    b: list[dict[str, Any]] = []
    plant = 1
    for index in range(12):
        words = [old_vocab[index % len(old_vocab)], new_a[index % len(new_a)], new_a[(index + 7) % len(new_a)]]
        a.append(_normal_row(plant, "2026-11-A", words, rng=rng, length=32 + index))
        plant += 1
    first = a[0]
    a.append({
        **first,
        "sample_id": "P00001-2026-11-A-R1",
        "description": f"{new_a[0]} {new_a[0]} {new_a[1]} duplicate_payload",
    })
    a.append({
        **a[1],
        "sample_id": "P00002-2026-11-A-R1",
        "growth": _sequence(rng, 40, 1.9, 0.5),
    })
    a.append(_normal_row(plant, "2026-11-A", [], rng=rng, description=""))
    plant += 1
    a.append(_normal_row(plant, "2026-11-A", [new_a[1]], rng=rng))
    plant += 1
    a.append({
        "sample_id": f"P{plant:05d}-2026-11-A-R0",
        "plant_id": f"PLANT-{plant:05d}",
        "observation_batch": "2026-11-A",
        "frequency_tag": "daily",
        "growth": [],
        "description": f"{old_vocab[2]} {new_a[2]} missing_sequence_text",
    })
    plant += 1
    a.append({
        "sample_id": f"P{plant:05d}-2026-11-A-R0",
        "plant_id": f"PLANT-{plant:05d}",
        "observation_batch": "2026-11-A",
        "frequency_tag": "daily",
        "growth": [None, None, None],
        "description": "",
    })
    plant += 1
    a.append(_normal_row(plant, "2026-11-A", [old_vocab[3], new_a[3]], rng=rng, length=512))
    plant += 1

    for index in range(12):
        words = [old_vocab[(index + 11) % len(old_vocab)], new_b[index % len(new_b)], old_vocab[index]]
        b.append(_normal_row(plant, "2026-11-B", words, rng=rng, length=36 + index))
        plant += 1
    b.append({
        **a[2],
        "sample_id": "P00003-2026-11-B-R1",
        "observation_batch": "2026-11-A",
        "description": f"{new_a[0]} {new_a[1]} repeated_from_prior_batch",
    })
    b.append({
        **a[3],
        "sample_id": "P00004-2026-11-B-R1",
        "observation_batch": "2026-11-A",
        "description": f"{new_a[2]} {new_a[2]} repeated_again",
    })
    b.append({
        "sample_id": f"P{plant:05d}-2026-11-B-R0",
        "plant_id": f"PLANT-{plant:05d}",
        "observation_batch": "2026-11-B",
        "frequency_tag": "monthly",
        "growth": [None] * 20,
        "description": f"{new_b[4]} {new_b[4]} description_still_counts",
    })
    plant += 1
    b.append(_normal_row(plant, "2026-11-B", [], rng=rng, description=""))
    plant += 1
    b.append(_normal_row(plant, "2026-11-B", [new_b[6], new_b[7]], rng=rng))
    plant += 1
    b.append(_normal_row(plant, "2026-11-B", [new_b[8]], rng=rng, length=128, frequency="daily"))
    plant += 1

    corpus = a + b
    for path, rows in ((sample_dir / "corpus_a.jsonl", a), (sample_dir / "corpus_b.jsonl", b), (sample_dir / "corpus_all.jsonl", corpus)):
        with open(path, "w", encoding="utf-8") as handle:
            for row in rows:
                handle.write(json.dumps(row, ensure_ascii=False) + "\n")

    counts = _count_descriptions(corpus, final_vocab)
    atomic_write_json(sample_dir / "word_counts.json", counts)
    manifest = {
        "old_vocab_size": len(old_vocab),
        "new_a_words": len(new_a),
        "new_b_words": len(new_b),
        "final_vocab_size": len(final_vocab),
        "corpus_a_samples": len(a),
        "corpus_b_samples": len(b),
        "corpus_all_samples": len(corpus),
        "word_counts": "word_counts.json",
    }
    atomic_write_json(sample_dir / "manifest.json", manifest)
    return {
        "root": str(root_path),
        "model_config": str(model_dir / "model_config.json"),
        "archive": str(model_dir / "old_embeddings.npz"),
        "corpus_a": str(sample_dir / "corpus_a.jsonl"),
        "corpus_b": str(sample_dir / "corpus_b.jsonl"),
        "corpus_all": str(sample_dir / "corpus_all.jsonl"),
        "vocab_a": str(sample_dir / "vocab_after_stage_a.json"),
        "vocab_final": str(sample_dir / "vocab_final.json"),
        "word_counts": str(sample_dir / "word_counts.json"),
        "manifest": manifest,
    }


def _count_descriptions(rows: Iterable[dict[str, Any]], vocab: list[str]) -> dict[str, int]:
    tokenizer = Tokenizer(vocab, mode="auto")
    seen_keys: set[tuple[str, str]] = set()
    counts = {word: 0 for word in vocab}
    for row in rows:
        key = (str(row.get("plant_id")), str(row.get("observation_batch")))
        if key in seen_keys:
            continue
        seen_keys.add(key)
        text = row.get("description") or ""
        tokens = row.get("tokens")
        for token in tokenizer.tokenize(text, tokens):
            if token in counts:
                counts[token] += 1
    return counts


def generate_benchmark_set(
    root: str | Path,
    *,
    samples: int = 12000,
    length: int = 512,
    old_vocab_size: int = 3000,
    new_word_count: int = 2000,
    dim: int = 64,
    seed: int = 20261211,
) -> dict[str, Any]:
    root_path = Path(root)
    model_dir = root_path / "model"
    data_dir = root_path / "data"
    model_dir.mkdir(parents=True, exist_ok=True)
    data_dir.mkdir(parents=True, exist_ok=True)
    old_vocab = _word_list("old", old_vocab_size, width=5)
    new_vocab = _word_list("new", new_word_count, width=5)
    final_vocab = old_vocab + new_vocab
    config = dict(DEFAULT_CONFIG)
    config.update({"embedding_dim": dim, "hidden_dim": max(dim, 32), "seed": seed})
    atomic_write_json(model_dir / "model_config.json", config)
    write_archive(model_dir / "old_embeddings.npz", old_vocab, dim, seed=seed, config=config)
    atomic_write_json(data_dir / "vocab_final.json", final_vocab)
    corpus_path = data_dir / "corpus_full.jsonl"
    counts: dict[str, int] = {word: 0 for word in final_vocab}
    rng = np.random.Generator(np.random.PCG64(seed))
    index = np.arange(length, dtype=np.float64)
    with open(corpus_path, "w", encoding="utf-8") as handle:
        for row_index in range(samples):
            plant = row_index + 1
            phase = (row_index % 97) * 0.013
            base = 0.4 + (row_index % 31) * 0.017
            values = (
                base
                + 0.19 * index / max(1, length - 1)
                + 0.13 * np.sin(index * 0.067 + phase)
                + rng.normal(0.0, 0.018, size=length)
            )
            words = [
                old_vocab[row_index % old_vocab_size],
                old_vocab[(row_index * 7 + 13) % old_vocab_size],
                new_vocab[row_index % new_word_count],
                new_vocab[(row_index * 5 + 17) % new_word_count],
                old_vocab[(row_index * 11 + 3) % old_vocab_size],
                new_vocab[(row_index * 13 + 29) % new_word_count],
            ]
            seen: set[str] = set()
            for word in words:
                counts[word] += 1
                seen.add(word)
            description = " ".join(words)
            record = {
                "sample_id": f"PERF-{plant:06d}",
                "plant_id": f"PLANT-{plant:06d}",
                "observation_batch": "2026-PERF",
                "frequency_tag": ["daily", "weekly", "monthly"][row_index % 3],
                "growth": [round(float(value), 6) for value in values],
                "description": description,
            }
            handle.write(json.dumps(record, ensure_ascii=False, separators=(",", ":")) + "\n")
    atomic_write_json(data_dir / "word_counts.json", counts)
    manifest = {
        "samples": samples,
        "length": length,
        "old_vocab_size": old_vocab_size,
        "new_word_count": new_word_count,
        "final_vocab_size": len(final_vocab),
        "dim": dim,
        "corpus": str(corpus_path),
    }
    atomic_write_json(data_dir / "manifest.json", manifest)
    return {
        "model_config": str(model_dir / "model_config.json"),
        "archive": str(model_dir / "old_embeddings.npz"),
        "corpus": str(corpus_path),
        "vocab_final": str(data_dir / "vocab_final.json"),
        "word_counts": str(data_dir / "word_counts.json"),
        "manifest": manifest,
    }


def generate_parity_set(
    root: str | Path,
    *,
    samples_per_stage: int = 1500,
    length: int = 512,
    old_vocab_size: int = 1000,
    new_a_count: int = 500,
    new_b_count: int = 500,
    dim: int = 48,
    seed: int = 20261211,
) -> dict[str, Any]:
    """Generate an allowed-size two-stage parity workload.

    Each expanding stage adds 500 words (inside 200..2000), total corpus is
    3000 samples of 512 observations, and some stage-A descriptions contain a
    stage-B word as an OOV token.  The latter proves that a word introduced in
    the second expansion still receives precisely the same history-derived row
    as a single-shot expansion of the final vocabulary.
    """

    root_path = Path(root)
    model_dir = root_path / "model"
    sample_dir = root_path / "data" / "sample"
    model_dir.mkdir(parents=True, exist_ok=True)
    sample_dir.mkdir(parents=True, exist_ok=True)
    old_vocab = _word_list("old", old_vocab_size, width=5)
    new_a = _word_list("newa", new_a_count, width=5)
    new_b = _word_list("newb", new_b_count, width=5)
    final_vocab = old_vocab + new_a + new_b
    config = dict(DEFAULT_CONFIG)
    config.update({"embedding_dim": dim, "hidden_dim": max(dim, 32), "seed": seed})
    atomic_write_json(model_dir / "model_config.json", config)
    write_archive(model_dir / "old_embeddings.npz", old_vocab, dim, seed=seed, config=config)
    atomic_write_json(model_dir / "vocab_old.json", old_vocab)
    atomic_write_json(sample_dir / "vocab_after_stage_a.json", old_vocab + new_a)
    atomic_write_json(sample_dir / "vocab_final.json", final_vocab)
    rng = np.random.Generator(np.random.PCG64(seed + 77))
    index = np.arange(length, dtype=np.float64)

    def write_stage(path: Path, count: int, stage: str) -> None:
        with open(path, "w", encoding="utf-8") as handle:
            for local in range(count):
                plant = len(old_vocab) + new_a_count + new_b_count + (stage == "b") * count + local + 1
                salt = local + (0 if stage == "a" else samples_per_stage)
                values = (
                    0.45
                    + 0.22 * index / max(1, length - 1)
                    + 0.11 * np.sin(index * 0.059 + (salt % 101) * 0.017)
                    + rng.normal(0.0, 0.02, size=length)
                )
                words = [
                    old_vocab[salt % old_vocab_size],
                    new_a[(salt * 3 + 7) % new_a_count],
                    new_a[(salt * 7 + 19) % new_a_count],
                    old_vocab[(salt * 11 + 5) % old_vocab_size],
                    old_vocab[(salt * 13 + 23) % old_vocab_size],
                ]
                if stage == "a" and local % 4 == 0:
                    words.append(new_b[(salt * 17 + 3) % new_b_count])
                else:
                    words.append(new_b[(salt * 17 + 3) % new_b_count])
                record = {
                    "sample_id": f"PAR-{stage.upper()}-{local:06d}",
                    "plant_id": f"PLANT-{plant:06d}",
                    "observation_batch": "2026-PARITY",
                    "frequency_tag": ["daily", "weekly", "monthly"][local % 3],
                    "growth": [round(float(value), 6) for value in values],
                    "description": " ".join(words),
                }
                handle.write(json.dumps(record, ensure_ascii=False, separators=(",", ":")) + "\n")

    corpus_a = sample_dir / "corpus_a.jsonl"
    corpus_b = sample_dir / "corpus_b.jsonl"
    corpus_all = sample_dir / "corpus_all.jsonl"
    write_stage(corpus_a, samples_per_stage, "a")
    write_stage(corpus_b, samples_per_stage, "b")
    with open(corpus_all, "w", encoding="utf-8") as handle:
        handle.write(corpus_a.read_text(encoding="utf-8"))
        handle.write(corpus_b.read_text(encoding="utf-8"))
    manifest = {
        "kind": "parity",
        "samples_per_stage": samples_per_stage,
        "total_samples": samples_per_stage * 2,
        "length": length,
        "old_vocab_size": old_vocab_size,
        "new_a_count": new_a_count,
        "new_b_count": new_b_count,
        "final_vocab_size": len(final_vocab),
        "dim": dim,
        "stage_a_contains_oov_stage_b_words": True,
    }
    atomic_write_json(sample_dir / "manifest.json", manifest)
    return {
        "model_config": str(model_dir / "model_config.json"),
        "archive": str(model_dir / "old_embeddings.npz"),
        "corpus_a": str(corpus_a),
        "corpus_b": str(corpus_b),
        "corpus_all": str(corpus_all),
        "vocab_a": str(sample_dir / "vocab_after_stage_a.json"),
        "vocab_final": str(sample_dir / "vocab_final.json"),
        "manifest": manifest,
    }
