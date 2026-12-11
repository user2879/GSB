from __future__ import annotations

import hashlib
import json
import os
import tempfile
from pathlib import Path
from typing import Any, Iterable

import numpy as np

from .errors import (
    E_INVALID_ARCHIVE,
    E_INVALID_CONFIG,
    E_INVALID_STATE,
    E_INVALID_VOCAB,
    E_OPTIONAL_DEPENDENCY,
    RootEmbedError,
)
from .state import EmbeddingState, History


def _json_default(value: Any) -> Any:
    if isinstance(value, np.ndarray):
        return value.tolist()
    if isinstance(value, np.generic):
        return value.item()
    if isinstance(value, Path):
        return str(value)
    raise TypeError(f"object of type {type(value).__name__} is not JSON serializable")


def canonical_json(value: Any) -> str:
    return json.dumps(
        value,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
        default=_json_default,
    )


def sha256_text(value: str) -> str:
    return hashlib.sha256(value.encode("utf-8")).hexdigest()


def sha256_file(path: str | os.PathLike[str], chunk_size: int = 1 << 20) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        while True:
            block = handle.read(chunk_size)
            if not block:
                break
            digest.update(block)
    return digest.hexdigest()


def _atomic_replace_bytes(path: Path, writer) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as handle:
            writer(handle)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_name, path)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except FileNotFoundError:
            pass
        raise


def atomic_write_text(path: str | os.PathLike[str], text: str) -> None:
    target = Path(path)

    def writer(handle) -> None:
        handle.write(text.encode("utf-8"))

    _atomic_replace_bytes(target, writer)


def atomic_write_json(path: str | os.PathLike[str], value: Any) -> None:
    atomic_write_text(
        path,
        json.dumps(value, ensure_ascii=False, indent=2, default=_json_default) + "\n",
    )


def read_json_file(path: str | os.PathLike[str]) -> Any:
    with open(path, "r", encoding="utf-8-sig") as handle:
        return json.load(handle)


def read_json_or_jsonl(path: str | os.PathLike[str]) -> Any:
    text = Path(path).read_text(encoding="utf-8-sig")
    stripped = text.lstrip()
    if not stripped:
        return []
    if stripped[0] in "[{":
        try:
            return json.loads(text)
        except json.JSONDecodeError:
            pass
    values = []
    for line in text.splitlines():
        line = line.strip()
        if line:
            values.append(json.loads(line))
    return values


def load_config_file(path: str | os.PathLike[str] | None) -> dict[str, Any]:
    if path is None:
        return {}
    if not Path(path).exists():
        raise RootEmbedError(E_INVALID_CONFIG, f"model config does not exist: {path}")
    suffix = Path(path).suffix.lower()
    if suffix in {".yaml", ".yml"}:
        try:
            import yaml  # type: ignore
        except Exception as exc:  # pragma: no cover - PyYAML is in the runtime image
            raise RootEmbedError(E_INVALID_CONFIG, f"cannot read YAML config: {exc}") from exc
        value = yaml.safe_load(Path(path).read_text(encoding="utf-8-sig"))
    elif suffix in {".npz", ".npy"}:
        loaded = load_array_payload(path)
        value = loaded.get("config", loaded.get("meta", loaded))
        if isinstance(value, str):
            value = json.loads(value)
    elif suffix in {".pt", ".pth", ".bin"}:
        payload = _load_torch_payload(path)
        value = payload.get("config", payload.get("model_config", payload))
    else:
        value = read_json_or_jsonl(path)
    if not isinstance(value, dict):
        raise RootEmbedError(E_INVALID_CONFIG, "model config must be a JSON/YAML object")
    if "config" in value and isinstance(value["config"], dict):
        merged = dict(value["config"])
        for key, item in value.items():
            if key != "config":
                merged.setdefault(key, item)
        value = merged
    if "model" in value and isinstance(value["model"], dict):
        merged = dict(value)
        for key, item in value["model"].items():
            merged.setdefault(key, item)
        value = merged
    return value


def _decode_text(value: Any) -> str:
    if isinstance(value, bytes):
        return value.decode("utf-8")
    return str(value)


def normalize_vocab(values: Any) -> list[str]:
    if isinstance(values, np.ndarray):
        values = values.tolist()
    if isinstance(values, dict):
        for key in (
            "vocab",
            "words",
            "tokens",
            "entries",
            "old_vocab",
            "old_words",
            "old_vocabulary",
            "vocabulary",
            "word_list",
            "id_to_token",
            "stoi",
            "token_to_id",
            "token_to_idx",
            "word_to_idx",
        ):
            if key in values:
                return normalize_vocab(values[key])
        try:
            pairs = sorted((int(row), _decode_text(token)) for token, row in values.items())
        except Exception as exc:
            raise RootEmbedError(E_INVALID_VOCAB, "vocabulary mapping values must be row indices") from exc
        if pairs:
            return [token for _, token in pairs]
        raise RootEmbedError(E_INVALID_VOCAB, "cannot infer ordered vocabulary from mapping")
    if isinstance(values, str):
        return [line.strip() for line in values.splitlines() if line.strip()]
    if not isinstance(values, Iterable):
        raise RootEmbedError(E_INVALID_VOCAB, "vocabulary must be an ordered sequence")
    result: list[str] = []
    for item in values:
        if isinstance(item, dict):
            for key in ("word", "token", "term", "text"):
                if key in item:
                    result.append(_decode_text(item[key]))
                    break
            else:
                raise RootEmbedError(E_INVALID_VOCAB, "vocabulary object has no word field")
        elif isinstance(item, (list, tuple)) and len(item) >= 1:
            result.append(_decode_text(item[0]))
        else:
            result.append(_decode_text(item))
    return result


def load_vocab(path: str | os.PathLike[str] | None) -> list[str]:
    if path is None:
        return []
    suffix = Path(path).suffix.lower()
    try:
        if suffix == ".npz":
            payload = load_array_payload(path)
            for key in (
                "vocab",
                "words",
                "tokens",
                "old_vocab",
                "old_words",
                "old_vocabulary",
                "vocabulary",
                "word_list",
                "id_to_token",
                "stoi",
                "token_to_id",
                "token_to_idx",
                "word_to_idx",
            ):
                if key in payload:
                    return normalize_vocab(payload[key])
            raise RootEmbedError(E_INVALID_VOCAB, "NPZ vocabulary has no vocab/words array")
        if suffix == ".npy":
            return normalize_vocab(np.load(path, allow_pickle=False))
        if suffix in {".pt", ".pth", ".bin"}:
            payload = _load_torch_payload(path)
            for key in (
                "vocab",
                "words",
                "tokens",
                "old_vocab",
                "old_words",
                "old_vocabulary",
                "vocabulary",
                "word_list",
                "id_to_token",
                "stoi",
                "token_to_id",
                "token_to_idx",
                "word_to_idx",
            ):
                if key in payload:
                    return normalize_vocab(payload[key])
            raise RootEmbedError(E_INVALID_VOCAB, "torch vocabulary has no vocab/words entry")
        if suffix in {".json", ".jsonl", ".ndjson"}:
            value = read_json_or_jsonl(path)
            if isinstance(value, list) and value and isinstance(value[0], str):
                return normalize_vocab(value)
            if isinstance(value, list):
                return normalize_vocab(value)
            return normalize_vocab(value)
        return normalize_vocab(Path(path).read_text(encoding="utf-8-sig"))
    except RootEmbedError:
        raise
    except Exception as exc:
        raise RootEmbedError(E_INVALID_VOCAB, f"cannot load vocabulary: {exc}") from exc


def load_word_counts(path: str | os.PathLike[str] | None) -> dict[str, int]:
    if path is None:
        return {}
    suffix = Path(path).suffix.lower()
    try:
        if suffix == ".npz":
            payload = load_array_payload(path)
            for key in ("counts", "word_counts", "occurrences", "count", "word_freq", "freq"):
                if key in payload:
                    raw = payload[key]
                    if isinstance(raw, dict):
                        return {str(k): int(v) for k, v in raw.items()}
                    vocab = payload.get("vocab", payload.get("words"))
                    if vocab is None:
                        raise RootEmbedError(E_INVALID_VOCAB, "count NPZ has no aligned vocabulary")
                    words = normalize_vocab(vocab)
                    values = np.asarray(raw).reshape(-1).tolist()
                    return {word: int(value) for word, value in zip(words, values)}
            if "meta_json" in payload:
                meta = json.loads(_decode_text(payload["meta_json"]))
                value = meta.get("word_counts", meta.get("archived_word_counts"))
                if isinstance(value, dict):
                    return {str(k): int(v) for k, v in value.items()}
            raise RootEmbedError(E_INVALID_VOCAB, "count NPZ has no counts array")
        if suffix in {".pt", ".pth", ".bin"}:
            payload = _load_torch_payload(path)
            for key in ("counts", "word_counts", "occurrences", "count", "word_freq", "freq"):
                if key in payload:
                    raw = payload[key]
                    if isinstance(raw, dict):
                        return {str(k): int(v) for k, v in raw.items()}
                    words = normalize_vocab(payload.get("vocab", payload.get("words", [])))
                    return {
                        word: int(value)
                        for word, value in zip(words, np.asarray(raw).reshape(-1).tolist())
                    }
            raise RootEmbedError(E_INVALID_VOCAB, "torch count file has no counts entry")
        if suffix in {".json", ".jsonl", ".ndjson"}:
            value = read_json_or_jsonl(path)
            if isinstance(value, list):
                result: dict[str, int] = {}
                for item in value:
                    if isinstance(item, dict):
                        word = item.get("word", item.get("token", item.get("term")))
                        count = item.get("count", item.get("occurrences", item.get("n")))
                        if word is None or count is None:
                            raise RootEmbedError(E_INVALID_VOCAB, "count record is missing word/count")
                        result[str(word)] = int(count)
                    elif isinstance(item, (list, tuple)) and len(item) >= 2:
                        result[str(item[0])] = int(item[1])
                    else:
                        raise RootEmbedError(E_INVALID_VOCAB, "unsupported count record")
                return result
            if isinstance(value, dict):
                for key in ("word_counts", "counts", "occurrences", "per_word"):
                    if isinstance(value.get(key), dict):
                        return {str(k): int(v) for k, v in value[key].items()}
                if all(not isinstance(item, (dict, list)) for item in value.values()):
                    return {str(k): int(v) for k, v in value.items()}
            raise RootEmbedError(E_INVALID_VOCAB, "cannot infer word counts from JSON")
        result = {}
        for line in Path(path).read_text(encoding="utf-8-sig").splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            if "\t" in line:
                parts = line.split("\t")
            else:
                parts = line.rsplit(None, 1)
            if len(parts) < 2:
                raise RootEmbedError(E_INVALID_VOCAB, f"bad count line: {line!r}")
            result[parts[0].strip()] = int(parts[1].strip())
        return result
    except RootEmbedError:
        raise
    except Exception as exc:
        raise RootEmbedError(E_INVALID_VOCAB, f"cannot load word counts: {exc}") from exc


def _load_torch_payload(path: str | os.PathLike[str]) -> dict[str, Any]:
    try:
        import torch  # type: ignore
    except Exception as exc:
        raise RootEmbedError(
            E_OPTIONAL_DEPENDENCY,
            "PyTorch is required to read this .pt/.pth archive in the current interpreter",
            {"path": str(path), "error": str(exc)},
        ) from exc
    try:
        try:
            payload = torch.load(path, map_location="cpu", weights_only=False)
        except TypeError:  # older torch
            payload = torch.load(path, map_location="cpu")
    except Exception as exc:
        raise RootEmbedError(E_INVALID_ARCHIVE, f"cannot load torch archive: {exc}") from exc
    if not isinstance(payload, dict):
        raise RootEmbedError(E_INVALID_ARCHIVE, "torch archive must contain a mapping")
    return {str(key): _to_numpy(value) for key, value in payload.items()}


def _to_numpy(value: Any) -> Any:
    if hasattr(value, "detach") and callable(value.detach):
        try:
            return value.detach().cpu().numpy()
        except Exception:
            pass
    if isinstance(value, dict):
        return {str(k): _to_numpy(v) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [_to_numpy(v) for v in value]
    return value


def load_array_payload(path: str | os.PathLike[str]) -> dict[str, Any]:
    suffix = Path(path).suffix.lower()
    if suffix == ".npz":
        with np.load(path, allow_pickle=False) as payload:
            return {str(key): np.array(payload[key], copy=True) for key in payload.files}
    if suffix == ".npy":
        return {"array": np.load(path, allow_pickle=False)}
    if suffix in {".pt", ".pth", ".bin"}:
        return _load_torch_payload(path)
    if suffix in {".json", ".jsonl", ".ndjson"}:
        value = read_json_file(path)
        if not isinstance(value, dict):
            raise RootEmbedError(E_INVALID_STATE, "JSON state archive must be an object")
        result: dict[str, Any] = {}
        for key, item in value.items():
            if key in {"meta_json", "schema", "schema_version"}:
                result[key] = np.asarray([item] if not isinstance(item, list) else item)
            elif isinstance(item, list):
                result[key] = np.asarray(item)
            else:
                result[key] = np.asarray([item])
        return result
    raise RootEmbedError(E_INVALID_ARCHIVE, f"unsupported array archive: {path}")


def _array_text(payload: dict[str, Any], key: str, default: str = "") -> str:
    if key not in payload:
        return default
    value = payload[key]
    array = np.asarray(value).reshape(-1)
    if array.size == 0:
        return default
    return _decode_text(array[0])


def _find_embeddings(payload: dict[str, Any]) -> np.ndarray:
    for key in (
        "embeddings",
        "embedding",
        "old_embeddings",
        "old_rows",
        "rows",
        "weights",
        "weight",
        "state_dict.embedding.weight",
        "embedding_weight",
        "old_weight",
        "matrix",
        "array",
        "old_emb",
        "old_matrix",
        "embedding_matrix",
        "emb",
    ):
        if key in payload:
            value = payload[key]
            if isinstance(value, dict):
                value = value.get("weight", value.get("embeddings"))
            if value is not None:
                array = np.asarray(value)
                if array.ndim == 2:
                    return array
    raise RootEmbedError(E_INVALID_ARCHIVE, "archive has no two-dimensional embedding matrix")


def _find_vocab(payload: dict[str, Any], explicit_vocab: str | None) -> list[str]:
    for key in (
        "vocab",
        "words",
        "tokens",
        "old_vocab",
        "old_words",
        "old_vocabulary",
        "vocabulary",
        "word_list",
        "id_to_token",
        "token_to_id",
        "token_to_idx",
        "word_to_idx",
        "stoi",
    ):
        if key in payload:
            return normalize_vocab(payload[key])
    if "meta_json" in payload:
        meta = json.loads(_array_text(payload, "meta_json", "{}"))
        for key in ("vocab", "words"):
            if key in meta:
                return normalize_vocab(meta[key])
    if explicit_vocab is not None:
        return load_vocab(explicit_vocab)
    return []


def load_archive(
    path: str | os.PathLike[str] | None,
    explicit_vocab: str | os.PathLike[str] | None = None,
) -> tuple[list[str], np.ndarray, dict[str, Any]]:
    if path is None:
        raise RootEmbedError(E_INVALID_ARCHIVE, "--old-embeddings is required without --state-in")
    if not Path(path).exists():
        raise RootEmbedError(E_INVALID_ARCHIVE, f"old embedding archive does not exist: {path}")
    suffix = Path(path).suffix.lower()
    if suffix in {".json", ".jsonl", ".ndjson"} and suffix != ".jsonl":
        value = read_json_file(path)
        if isinstance(value, dict):
            payload = value
        elif isinstance(value, list):
            payload = {"embeddings": np.asarray(value)}
        else:
            raise RootEmbedError(E_INVALID_ARCHIVE, "JSON archive must be an object")
    elif suffix == ".txt" or suffix == "":
        matrix = np.loadtxt(path, dtype=np.float64, ndmin=2)
        payload = {"embeddings": matrix}
    else:
        payload = load_array_payload(path)
    embeddings = _find_embeddings(payload)
    vocab = _find_vocab(payload, str(explicit_vocab) if explicit_vocab is not None else None)
    if "old_vocab_size" in payload:
        old_size = int(np.asarray(payload["old_vocab_size"]).reshape(-1)[0])
    elif vocab:
        old_size = min(len(vocab), int(embeddings.shape[0]))
    else:
        old_size = int(embeddings.shape[0])
    if old_size < 0 or old_size > embeddings.shape[0]:
        raise RootEmbedError(E_INVALID_ARCHIVE, "old_vocab_size is outside the archive matrix")
    if vocab:
        if len(vocab) < old_size:
            raise RootEmbedError(E_INVALID_ARCHIVE, "vocabulary is shorter than old_vocab_size")
        vocab = vocab[:old_size]
    if len(vocab) != old_size:
        raise RootEmbedError(
            E_INVALID_ARCHIVE,
            "the old vocabulary must be supplied by --vocab or embedded in the archive",
        )
    if len(set(vocab)) != len(vocab):
        raise RootEmbedError(E_INVALID_ARCHIVE, "old vocabulary contains duplicate entries")
    embeddings = np.asarray(embeddings[:old_size])
    if embeddings.ndim != 2:
        raise RootEmbedError(E_INVALID_ARCHIVE, "old embeddings must be two-dimensional")
    if not np.issubdtype(embeddings.dtype, np.floating):
        embeddings = embeddings.astype(np.float32)
    return vocab, embeddings, payload


def is_state_payload(payload: dict[str, Any]) -> bool:
    return "meta_json" in payload and "history_descriptions" in payload and "token_sums" in payload


def load_state(path: str | os.PathLike[str]) -> EmbeddingState:
    if not Path(path).exists():
        raise RootEmbedError(E_INVALID_STATE, f"continuation state does not exist: {path}")
    payload = load_array_payload(path)
    if not is_state_payload(payload):
        raise RootEmbedError(E_INVALID_STATE, "archive is not a rootembed continuation state")
    try:
        meta = json.loads(_array_text(payload, "meta_json", "{}"))
        vocab = normalize_vocab(payload["vocab"])
        old_size = int(np.asarray(payload["old_vocab_size"]).reshape(-1)[0])
        embeddings = np.asarray(payload["embeddings"])
        old_embeddings = np.asarray(payload["old_embeddings"])
        token_sums = np.asarray(payload["token_sums"], dtype=np.float64)
        token_counts = np.asarray(payload["token_counts"], dtype=np.int64)
        token_sample_counts = np.asarray(payload["token_sample_counts"], dtype=np.int64)
        history = History(
            plant_ids=np.asarray(payload.get("history_plant_ids", []), dtype=object),
            batch_ids=np.asarray(payload.get("history_batch_ids", []), dtype=object),
            sample_ids=np.asarray(payload.get("history_sample_ids", []), dtype=object),
            descriptions=np.asarray(payload.get("history_descriptions", []), dtype=object),
            tokens_json=np.asarray(payload.get("history_tokens_json", []), dtype=object),
            frequency_tags=np.asarray(payload.get("history_frequency_tags", []), dtype=object),
            missing_sequence=np.asarray(payload.get("history_missing_sequence", []), dtype=bool),
            description_present=np.asarray(
                payload.get("history_description_present", []), dtype=bool
            ),
            source_index=np.asarray(payload.get("history_source_index", []), dtype=np.int64),
            contexts=np.asarray(payload.get("history_contexts", np.empty((0, embeddings.shape[1])))),
        )
    except RootEmbedError:
        raise
    except Exception as exc:
        raise RootEmbedError(E_INVALID_STATE, f"cannot decode continuation state: {exc}") from exc
    config = meta.get("config", {})
    if not isinstance(config, dict):
        config = {}
    return EmbeddingState(
        vocab=vocab,
        old_vocab_size=old_size,
        old_embeddings=old_embeddings,
        embeddings=embeddings,
        token_sums=token_sums,
        token_counts=token_counts,
        token_sample_counts=token_sample_counts,
        history=history,
        config=config,
        config_fingerprint=str(meta.get("config_fingerprint", "")),
        metadata=meta,
    )


def state_arrays(state: EmbeddingState, meta: dict[str, Any]) -> dict[str, Any]:
    history = state.history
    arrays: dict[str, Any] = {
        "schema_version": np.asarray([1], dtype=np.int64),
        "vocab": np.asarray(state.vocab, dtype=str),
        "old_vocab_size": np.asarray([state.old_vocab_size], dtype=np.int64),
        "embeddings": np.asarray(state.embeddings),
        "old_embeddings": np.asarray(state.old_embeddings),
        "token_sums": np.asarray(state.token_sums, dtype=np.float64),
        "token_counts": np.asarray(state.token_counts, dtype=np.int64),
        "token_sample_counts": np.asarray(state.token_sample_counts, dtype=np.int64),
        "update_counts": np.asarray(state.token_counts, dtype=np.int64),
        "sample_update_counts": np.asarray(state.token_sample_counts, dtype=np.int64),
        "history_plant_ids": np.asarray(history.plant_ids, dtype=str),
        "history_batch_ids": np.asarray(history.batch_ids, dtype=str),
        "history_sample_ids": np.asarray(history.sample_ids, dtype=str),
        "history_descriptions": np.asarray(history.descriptions, dtype=str),
        "history_tokens_json": np.asarray(history.tokens_json, dtype=str),
        "history_frequency_tags": np.asarray(history.frequency_tags, dtype=str),
        "history_missing_sequence": np.asarray(history.missing_sequence, dtype=bool),
        "history_description_present": np.asarray(history.description_present, dtype=bool),
        "history_source_index": np.asarray(history.source_index, dtype=np.int64),
        "history_contexts": np.asarray(history.contexts),
        "meta_json": np.asarray(canonical_json(meta), dtype=str),
    }
    return arrays


def save_state(path: str | os.PathLike[str], state: EmbeddingState, meta: dict[str, Any]) -> None:
    target = Path(path)
    suffix = target.suffix.lower()
    arrays = state_arrays(state, meta)
    if suffix in {".pt", ".pth", ".bin"}:
        try:
            import torch  # type: ignore
        except Exception as exc:
            raise RootEmbedError(
                E_OPTIONAL_DEPENDENCY,
                "PyTorch is required to write .pt/.pth output in this interpreter",
                {"path": str(target), "error": str(exc)},
            ) from exc

        def to_torch(value: Any) -> Any:
            if isinstance(value, np.ndarray):
                if value.dtype.kind in {"U", "S", "O"}:
                    return value.tolist()
                return torch.from_numpy(np.ascontiguousarray(value))
            if isinstance(value, np.generic):
                return value.item()
            return value

        def writer(handle) -> None:
            torch.save({key: to_torch(value) for key, value in arrays.items()}, handle)

        _atomic_replace_bytes(target, writer)
        return
    if suffix in {".json", ".jsonl", ".ndjson"}:
        value = {key: _jsonable(array) for key, array in arrays.items()}
        atomic_write_json(target, value)
        return
    if suffix == ".npy":
        np.save(target, state.embeddings, allow_pickle=False)
        return

    def writer(handle) -> None:
        np.savez(handle, **arrays)

    _atomic_replace_bytes(target, writer)


def _jsonable(value: Any) -> Any:
    if isinstance(value, np.ndarray):
        if value.dtype == object:
            return value.tolist()
        return value.tolist()
    return value


def sidecar_path(output: str | os.PathLike[str], suffix: str) -> Path:
    path = Path(output)
    if path.suffix:
        return path.with_name(path.stem + suffix)
    return path.with_name(path.name + suffix)


def write_report(path: str | os.PathLike[str] | None, report: dict[str, Any]) -> Path | None:
    if path is None:
        return None
    target = Path(path)
    atomic_write_json(target, report)
    return target
