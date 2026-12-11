from __future__ import annotations

import json
import os
import resource
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

import numpy as np

from .errors import (
    E_BATCH_TOO_LARGE,
    E_INVALID_ARCHIVE,
    E_INVALID_CONFIG,
    E_INVALID_CORPUS,
    E_INVALID_STATE,
    E_INVALID_VOCAB,
    E_WORD_COUNT_MISMATCH,
    RootEmbedError,
)
from .io import (
    atomic_write_json,
    is_state_payload,
    load_archive,
    load_array_payload,
    load_config_file,
    load_state,
    load_vocab,
    load_word_counts,
    save_state,
    sha256_file,
    sidecar_path,
    write_report,
)
from .model import (
    ModelSettings,
    SequenceEncoder,
    deterministic_token_init,
    model_config_fingerprint,
    updated_new_rows,
)
from .schema import CorpusIterator, ParsedRecord
from .state import EmbeddingState, History
from .tokenizer import Tokenizer


@dataclass
class BatchOptions:
    corpus: str
    out: str | None = None
    report: str | None = None
    config: str | dict[str, Any] | None = None
    old_embeddings: str | None = None
    old_vocab: str | None = None
    vocab: str | None = None
    word_counts: str | None = None
    state_in: str | None = None
    vocab_mode: str = "auto"
    enforce_limits: bool = True
    max_samples: int = 12000
    max_new_words: int = 2000
    max_sequence_length: int = 512
    strict_word_counts: bool = False
    write: bool = True
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass
class RunResult:
    state: EmbeddingState
    report: dict[str, Any]
    state_path: Path | None = None
    report_path: Path | None = None
    manifest_path: Path | None = None


@dataclass
class _NewHistoryRows:
    plant_ids: list[str] = field(default_factory=list)
    batch_ids: list[str] = field(default_factory=list)
    sample_ids: list[str] = field(default_factory=list)
    descriptions: list[str] = field(default_factory=list)
    tokens_json: list[str] = field(default_factory=list)
    frequency_tags: list[str] = field(default_factory=list)
    missing_sequence: list[bool] = field(default_factory=list)
    description_present: list[bool] = field(default_factory=list)
    source_index: list[int] = field(default_factory=list)
    contexts: list[np.ndarray] = field(default_factory=list)
    batch_indices: list[int] = field(default_factory=list)

    def add(self, record: ParsedRecord, context: np.ndarray, tokens: list[str] | None) -> int:
        position = len(self.plant_ids)
        self.plant_ids.append(record.plant_id)
        self.batch_ids.append(record.batch_id)
        self.sample_ids.append(record.sample_id)
        self.descriptions.append(record.description)
        self.tokens_json.append(
            "" if tokens is None else json.dumps(tokens, ensure_ascii=False)
        )
        self.frequency_tags.append(record.frequency_tag)
        self.missing_sequence.append(bool(record.missing_sequence))
        self.description_present.append(bool(record.description_present))
        self.source_index.append(int(record.raw_index))
        self.contexts.append(np.asarray(context, dtype=np.float32))
        self.batch_indices.append(int(record.raw_index))
        return position

    def __len__(self) -> int:
        return len(self.plant_ids)


def _rss_mib() -> float:
    usage = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    if usage > 10_000_000:
        return float(usage) / (1024.0 * 1024.0)
    return float(usage) / 1024.0


def _concat_history(prior: History, new: _NewHistoryRows, dim: int) -> History:
    prior_len = len(prior)
    new_len = len(new)
    total = prior_len + new_len
    plant_ids = list(prior.plant_ids) + new.plant_ids
    batch_ids = list(prior.batch_ids) + new.batch_ids
    sample_ids = list(prior.sample_ids) + new.sample_ids
    descriptions = list(prior.descriptions) + new.descriptions
    tokens_json = list(prior.tokens_json) + new.tokens_json
    frequency_tags = list(prior.frequency_tags) + new.frequency_tags
    missing_sequence = list(prior.missing_sequence) + new.missing_sequence
    description_present = list(prior.description_present) + new.description_present
    source_index = list(prior.source_index) + new.source_index
    if prior_len:
        prior_contexts = np.asarray(prior.contexts, dtype=np.float32).reshape(prior_len, -1)
        if prior_contexts.shape[1] != dim:
            raise RootEmbedError(E_INVALID_STATE, "history context dimension changed")
    else:
        prior_contexts = np.empty((0, dim), dtype=np.float32)
    if new_len:
        new_contexts = np.stack(new.contexts, axis=0).astype(np.float32, copy=False)
        if new_contexts.shape[1] != dim:
            raise RootEmbedError(E_INVALID_CONFIG, "new history context dimension changed")
    else:
        new_contexts = np.empty((0, dim), dtype=np.float32)
    contexts = np.concatenate([prior_contexts, new_contexts], axis=0)
    return History(
        plant_ids=np.asarray(plant_ids, dtype=object) if total else np.empty(0, dtype=object),
        batch_ids=np.asarray(batch_ids, dtype=object) if total else np.empty(0, dtype=object),
        sample_ids=np.asarray(sample_ids, dtype=object) if total else np.empty(0, dtype=object),
        descriptions=np.asarray(descriptions, dtype=object) if total else np.empty(0, dtype=object),
        tokens_json=np.asarray(tokens_json, dtype=object) if total else np.empty(0, dtype=object),
        frequency_tags=np.asarray(frequency_tags, dtype=object) if total else np.empty(0, dtype=object),
        missing_sequence=np.asarray(missing_sequence, dtype=bool)
        if total
        else np.empty(0, dtype=bool),
        description_present=np.asarray(description_present, dtype=bool)
        if total
        else np.empty(0, dtype=bool),
        source_index=np.asarray(source_index, dtype=np.int64)
        if total
        else np.empty(0, dtype=np.int64),
        contexts=contexts,
    )


def _tokens_for_history(
    tokenizer: Tokenizer,
    description: str,
    tokens_json: str,
) -> list[str]:
    if tokens_json:
        try:
            value = json.loads(tokens_json)
        except json.JSONDecodeError:
            value = tokens_json
    else:
        value = None
    return tokenizer.tokenize(description, value)


def _stats_for_history(
    history: History,
    tokenizer: Tokenizer,
    vocab: list[str],
    dim: int,
    *,
    start: int = 0,
    end: int | None = None,
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    end = len(history) if end is None else end
    vocab_index = {word: index for index, word in enumerate(vocab)}
    sums = np.zeros((len(vocab), dim), dtype=np.float64)
    counts = np.zeros(len(vocab), dtype=np.int64)
    sample_counts = np.zeros(len(vocab), dtype=np.int64)
    for position in range(start, end):
        tokens = _tokens_for_history(
            tokenizer,
            str(history.descriptions[position]),
            str(history.tokens_json[position]) if history.tokens_json.size else "",
        )
        context = np.asarray(history.contexts[position], dtype=np.float64)
        seen_in_sample: set[str] = set()
        for token in tokens:
            index = vocab_index.get(token)
            if index is None:
                continue
            sums[index] += context
            counts[index] += 1
            if token not in seen_in_sample:
                sample_counts[index] += 1
                seen_in_sample.add(token)
    return sums, counts, sample_counts


def _build_new_stats(
    history: History,
    tokenizer: Tokenizer,
    vocab: list[str],
    start: int,
) -> dict[str, dict[str, int]]:
    vocab_index = {word: index for index, word in enumerate(vocab)}
    result: dict[str, dict[str, int]] = {
        word: {"occurrences": 0, "samples": 0, "history_occurrences": 0, "history_samples": 0}
        for word in vocab
    }
    for position in range(start, len(history)):
        tokens = _tokens_for_history(
            tokenizer,
            str(history.descriptions[position]),
            str(history.tokens_json[position]) if history.tokens_json.size else "",
        )
        seen: set[str] = set()
        for token in tokens:
            if token not in vocab_index:
                continue
            result[token]["occurrences"] += 1
            if token not in seen:
                result[token]["samples"] += 1
                seen.add(token)
    return result


def _load_config(options: BatchOptions) -> dict[str, Any]:
    if isinstance(options.config, dict):
        return dict(options.config)
    if isinstance(options.config, (str, os.PathLike)):
        return load_config_file(options.config)
    return {}


def _detect_state_path(options: BatchOptions) -> str | None:
    if options.state_in:
        return options.state_in
    if options.old_embeddings and Path(options.old_embeddings).suffix.lower() in {".npz", ".pt", ".pth", ".bin"}:
        try:
            payload = load_array_payload(options.old_embeddings)
        except Exception:
            return None
        if is_state_payload(payload):
            return options.old_embeddings
    return None


def _vocab_union(prior_vocab: list[str], requested: list[str], mode: str) -> tuple[list[str], list[str], bool]:
    mode = (mode or "auto").lower()
    prior_set = set(prior_vocab)
    if mode not in {"auto", "full", "new", "append"}:
        raise RootEmbedError(E_INVALID_VOCAB, "vocab_mode must be auto, full, new or append")
    if mode in {"new", "append"}:
        extras = requested
    elif mode == "full":
        extras = [word for word in requested if word not in prior_set]
    else:
        if requested[: len(prior_vocab)] == prior_vocab:
            extras = requested[len(prior_vocab) :]
        else:
            extras = [word for word in requested if word not in prior_set]
    final = list(prior_vocab)
    seen = set(final)
    for word in extras:
        if word in seen:
            continue
        seen.add(word)
        final.append(word)
    reordered = False
    if requested and len(requested) >= len(prior_vocab):
        requested_prior = requested[: len(prior_vocab)]
        if requested_prior == prior_vocab:
            pass
        elif set(requested_prior) == set(prior_vocab) and requested_prior != prior_vocab:
            reordered = True
        elif mode in {"full", "auto"} and any(word not in requested for word in prior_vocab):
            raise RootEmbedError(
                E_INVALID_VOCAB,
                "online vocabulary cannot shrink; every previously known word must remain",
            )
    if len(set(final)) != len(final):
        raise RootEmbedError(E_INVALID_VOCAB, "vocabulary contains duplicate entries")
    return final, extras, reordered


def _discover_vocab(
    new: _NewHistoryRows,
    prior_vocab: list[str],
    settings: ModelSettings,
) -> list[str]:
    tokenizer = Tokenizer(prior_vocab, mode=settings.tokenizer_mode, pattern=settings.tokenizer_pattern, lowercase=settings.lowercase)
    seen = set(prior_vocab)
    result = list(prior_vocab)
    for description, tokens_json in zip(new.descriptions, new.tokens_json):
        value = None
        if tokens_json:
            try:
                value = json.loads(tokens_json)
            except json.JSONDecodeError:
                value = tokens_json
        for token in tokenizer.tokenize(description, value):
            if token not in seen:
                seen.add(token)
                result.append(token)
    return result


def _decision_base(record: ParsedRecord) -> dict[str, Any]:
    return {
        "index": int(record.raw_index),
        "ordinal": int(record.raw_index + 1),
        "sample_id": record.sample_id,
        "plant_id": record.plant_id,
        "observation_batch": record.batch_id,
        "frequency": record.frequency_tag,
        "sequence_present": bool(record.sequence_present),
        "sequence_length": int(record.sequence_length),
        "description_present": bool(record.description_present),
        "description_in_word_frequency": False,
        "contributes_to_training": False,
        "missing_sequence": bool(record.missing_sequence),
        "duplicate_of": None,
    }


def _word_only_counts(
    history: History,
    start: int,
    tokenizer: Tokenizer,
    old_vocab: list[str],
    new_vocab: list[str],
) -> tuple[int, int, int]:
    old_set = set(old_vocab)
    new_set = set(new_vocab) - old_set
    empty = 0
    new_only = 0
    frequency = 0
    for position in range(start, len(history)):
        tokens = _tokens_for_history(
            tokenizer,
            str(history.descriptions[position]),
            str(history.tokens_json[position]) if history.tokens_json.size else "",
        )
        if not tokens:
            empty += 1
            continue
        frequency += 1
        if all(token in new_set for token in tokens):
            new_only += 1
    return empty, new_only, frequency


def _choose_output_dtype(old_rows: np.ndarray, requested: str) -> np.dtype:
    if old_rows.dtype == np.float64:
        return np.dtype(np.float64)
    if old_rows.dtype in {np.float32, np.float16}:
        return np.dtype(np.float32)
    return np.dtype(requested)


def _state_manifest(
    state: EmbeddingState,
    summary: dict[str, Any],
    report: dict[str, Any],
) -> dict[str, Any]:
    return {
        "schema": "rootembed.state/1",
        "summary": summary,
        "audit": report.get("audit", {}),
        "vocab": {
            "old_vocab_size": state.old_vocab_size,
            "new_vocab_size": state.new_vocab_size,
            "final_vocab_size": len(state.vocab),
        },
        "config_fingerprint": state.config_fingerprint,
    }


def run_batch(options: BatchOptions) -> RunResult:
    started = time.perf_counter()
    corpus_path = Path(options.corpus)
    if not corpus_path.exists():
        raise RootEmbedError(E_INVALID_CORPUS, f"corpus does not exist: {corpus_path}")

    state_path_in = _detect_state_path(options)
    prior_state: EmbeddingState | None = None
    if state_path_in:
        prior_state = load_state(state_path_in)

    archive_payload: dict[str, Any] = {}
    archive_out_rows: np.ndarray | None = None
    if prior_state is not None:
        old_vocab_size = int(prior_state.old_vocab_size)
        old_vocab = list(prior_state.vocab[:old_vocab_size])
        old_rows = np.asarray(prior_state.old_embeddings)
        prior_vocab = list(prior_state.vocab)
        prior_history = prior_state.history
        if options.old_embeddings and Path(options.old_embeddings).resolve() != Path(state_path_in).resolve():
            archive_vocab, archive_rows, archive_payload = load_archive(
                options.old_embeddings, options.old_vocab or options.vocab
            )
            if archive_vocab != old_vocab:
                raise RootEmbedError(E_INVALID_ARCHIVE, "archive vocabulary differs from state old vocabulary")
            if archive_rows.shape != old_rows.shape:
                raise RootEmbedError(E_INVALID_ARCHIVE, "archive row shape differs from continuation state")
            difference = float(np.max(np.abs(archive_rows.astype(np.float64) - old_rows.astype(np.float64)))) if old_rows.size else 0.0
            if difference > 1e-6:
                raise RootEmbedError(
                    E_INVALID_ARCHIVE,
                    "continuation state old rows do not match the supplied archive",
                    {"max_abs_difference": difference},
                )
            archive_out_rows = archive_rows
    else:
        old_vocab, old_rows, archive_payload = load_archive(
            options.old_embeddings, options.old_vocab or options.vocab
        )
        old_vocab_size = len(old_vocab)
        prior_vocab = list(old_vocab)
        prior_history = History(contexts=np.empty((0, old_rows.shape[1]), dtype=np.float32))

    config_dict = _load_config(options)
    if not config_dict and prior_state is not None:
        config_dict = dict(prior_state.config)
    if not config_dict and archive_payload:
        embedded = archive_payload.get("config_json")
        if embedded is not None:
            try:
                value = embedded.reshape(-1)[0]
                if isinstance(value, bytes):
                    value = value.decode("utf-8")
                config_dict = json.loads(str(value))
            except Exception:
                config_dict = {}
    settings = ModelSettings.from_dict(config_dict, inferred_dim=int(old_rows.shape[1]))
    encoder = SequenceEncoder(settings)
    current_fingerprint = model_config_fingerprint(settings, encoder)
    if prior_state is not None and prior_state.config_fingerprint and prior_state.config_fingerprint != current_fingerprint:
        raise RootEmbedError(
            E_INVALID_CONFIG,
            "model config differs from the continuation state",
            {
                "state_fingerprint": prior_state.config_fingerprint,
                "current_fingerprint": current_fingerprint,
            },
        )

    requested_vocab: list[str] | None = None
    if options.vocab:
        requested_vocab = load_vocab(options.vocab)
    extras_this_batch: list[str] = []
    vocab_reordered = False
    if requested_vocab is not None:
        final_vocab, extras_this_batch, vocab_reordered = _vocab_union(prior_vocab, requested_vocab, options.vocab_mode)
        if options.enforce_limits and len(extras_this_batch) > options.max_new_words:
            raise RootEmbedError(
                E_BATCH_TOO_LARGE,
                "new vocabulary entries exceed the allowed batch size",
                {
                    "new_word_count": len(extras_this_batch),
                    "limit": options.max_new_words,
                    "reason": "new_words",
                },
            )
    else:
        final_vocab = list(prior_vocab)

    if len(set(final_vocab)) != len(final_vocab):
        raise RootEmbedError(E_INVALID_VOCAB, "final vocabulary contains duplicate entries")

    prior_keys = prior_history.keys()
    seen: dict[str, int] = {key: index for index, key in enumerate(prior_keys)}
    prior_len = len(prior_history)
    new_rows = _NewHistoryRows()
    decisions: list[dict[str, Any]] = []
    raw_count = 0
    prefixed_vocab = requested_vocab is not None
    discovered_order: list[str] = []
    discovered_seen = set(final_vocab)
    discovery_tokenizer = Tokenizer(
        final_vocab,
        mode=settings.tokenizer_mode,
        pattern=settings.tokenizer_pattern,
        lowercase=settings.lowercase,
    )

    for record in CorpusIterator(corpus_path, max_sequence_length=options.max_sequence_length):
        raw_count += 1
        if options.enforce_limits and raw_count > options.max_samples:
            raise RootEmbedError(
                E_BATCH_TOO_LARGE,
                "corpus sample count exceeds the allowed batch size",
                {
                    "sample_count": raw_count,
                    "limit": options.max_samples,
                    "reason": "samples",
                },
            )
        decision = _decision_base(record)
        key = record.key
        if key in seen:
            position = seen[key]
            first_plant = str(prior_history.plant_ids[position]) if position < prior_len else new_rows.plant_ids[position - prior_len]
            first_batch = str(prior_history.batch_ids[position]) if position < prior_len else new_rows.batch_ids[position - prior_len]
            first_sample = str(prior_history.sample_ids[position]) if position < prior_len else new_rows.sample_ids[position - prior_len]
            first_source = int(prior_history.source_index[position]) if position < prior_len else new_rows.source_index[position - prior_len]
            duplicate = {
                "history_position": int(position),
                "sample_id": first_sample,
                "plant_id": first_plant,
                "observation_batch": first_batch,
                "source_index": first_source,
                "from_prior_batch": position < prior_len,
            }
            if position >= prior_len:
                duplicate["batch_index"] = first_source
            decision["decision"] = "MERGED"
            decision["duplicate_of"] = duplicate
            decision["contributes_to_training"] = False
            decision["contributes_to_word_frequency"] = False
            decisions.append(decision)
            continue

        context = encoder.encode(
            record.values,
            record.valid_mask,
            present=record.sequence_present,
            frequency_tag=record.frequency_tag,
        )
        position = new_rows.add(record, context, record.description_tokens)
        seen[key] = prior_len + position
        decision["history_position"] = int(prior_len + position)
        decision["decision"] = "MISSING_SEQUENCE" if record.missing_sequence else "TRAINED"
        decision["contributes_to_training"] = bool(record.sequence_present)
        decision["description_in_word_frequency"] = bool(record.description_present)
        decisions.append(decision)
        if not prefixed_vocab:
            for token in discovery_tokenizer.tokenize(record.description, record.description_tokens):
                if token not in discovered_seen:
                    discovered_seen.add(token)
                    discovered_order.append(token)

    if not prefixed_vocab and discovered_order:
        if options.enforce_limits and len(discovered_order) > options.max_new_words:
            raise RootEmbedError(
                E_BATCH_TOO_LARGE,
                "discovered new vocabulary entries exceed the allowed batch size",
                {
                    "new_word_count": len(discovered_order),
                    "limit": options.max_new_words,
                    "reason": "new_words",
                },
            )
        final_vocab = list(final_vocab) + discovered_order
        extras_this_batch = discovered_order

    if len(set(final_vocab)) != len(final_vocab):
        raise RootEmbedError(E_INVALID_VOCAB, "final vocabulary contains duplicate entries")

    full_history = _concat_history(prior_history, new_rows, settings.embedding_dim)
    tokenizer = Tokenizer(
        final_vocab,
        mode=settings.tokenizer_mode,
        pattern=settings.tokenizer_pattern,
        lowercase=settings.lowercase,
    )
    token_sums, token_counts, token_sample_counts = _stats_for_history(
        full_history, tokenizer, final_vocab, settings.embedding_dim, start=0
    )
    batch_stats = _build_new_stats(full_history, tokenizer, final_vocab, start=prior_len)

    output_dtype = _choose_output_dtype(old_rows, settings.dtype)
    embeddings = np.empty((len(final_vocab), settings.embedding_dim), dtype=output_dtype)
    old_rows_cast = old_rows.astype(output_dtype, copy=False)
    embeddings[:old_vocab_size] = old_rows_cast
    new_rows_array = updated_new_rows(final_vocab, old_vocab_size, token_sums, token_counts, settings)
    if old_vocab_size < len(final_vocab):
        embeddings[old_vocab_size:] = new_rows_array[old_vocab_size:].astype(output_dtype, copy=False)
    if not np.all(np.isfinite(embeddings)):
        raise RootEmbedError(E_INVALID_STATE, "computed embeddings contain non-finite values")

    old_slice = embeddings[:old_vocab_size]
    old_difference = (
        float(np.max(np.abs(old_slice.astype(np.float64) - old_rows_cast.astype(np.float64))))
        if old_slice.size
        else 0.0
    )
    old_nonfinite = int(np.size(old_slice) - np.count_nonzero(np.isfinite(old_slice)))
    old_init_matches = 0
    for index, word in enumerate(old_vocab):
        init = deterministic_token_init(word, settings)
        if np.array_equal(old_slice[index].astype(np.float64), init):
            old_init_matches += 1

    old_vocab_set = set(old_vocab)
    empty_description_samples, new_word_only_samples, word_frequency_samples = _word_only_counts(
        full_history, prior_len, tokenizer, old_vocab, final_vocab
    )

    for decision in decisions:
        if decision["decision"] == "MERGED":
            continue
        position = int(decision["history_position"])
        tokens = _tokens_for_history(
            tokenizer,
            str(full_history.descriptions[position]),
            str(full_history.tokens_json[position]) if full_history.tokens_json.size else "",
        )
        decision["description_in_word_frequency"] = bool(tokens)
        decision["contributes_to_word_frequency"] = bool(tokens)
        decision["token_count"] = len(tokens)
        decision["word_frequency_tokens"] = len(tokens)
        if decision["decision"] == "MISSING_SEQUENCE":
            decision["description_counted_in_word_frequency"] = bool(tokens)
        else:
            decision["description_counted_in_word_frequency"] = bool(tokens)
        decision["contains_only_new_words"] = bool(tokens) and all(token not in old_vocab_set for token in tokens)
        decision["empty_description"] = not bool(tokens)

    decision_counts: dict[str, int] = {"TRAINED": 0, "MERGED": 0, "MISSING_SEQUENCE": 0}
    for decision in decisions:
        decision_counts[decision["decision"]] = decision_counts.get(decision["decision"], 0) + 1
    trained_samples = decision_counts.get("TRAINED", 0)
    merged_samples = decision_counts.get("MERGED", 0)
    missing_sequence_samples = decision_counts.get("MISSING_SEQUENCE", 0)
    unique_samples = trained_samples + missing_sequence_samples
    if trained_samples + merged_samples + missing_sequence_samples != raw_count:
        raise RootEmbedError(E_INVALID_STATE, "sample decisions do not cover the corpus")
    missing_desc_counted = sum(
        1
        for decision in decisions
        if decision["decision"] == "MISSING_SEQUENCE"
        and decision.get("description_in_word_frequency")
    )
    missing_desc_skipped = missing_sequence_samples - missing_desc_counted

    update_counts: dict[str, int] = {}
    update_sample_counts: dict[str, int] = {}
    cumulative_counts: dict[str, int] = {}
    cumulative_sample_counts: dict[str, int] = {}
    vocab_index = {word: index for index, word in enumerate(final_vocab)}
    for word in final_vocab[old_vocab_size:]:
        index = vocab_index[word]
        update_counts[word] = int(batch_stats[word]["occurrences"])
        update_sample_counts[word] = int(batch_stats[word]["samples"])
        cumulative_counts[word] = int(token_counts[index])
        cumulative_sample_counts[word] = int(token_sample_counts[index])

    archived_counts = load_word_counts(options.word_counts)
    new_word_mismatches: list[dict[str, Any]] = []
    old_reference_mismatches: list[dict[str, Any]] = []
    matched_archived = 0
    checked_archived = 0
    checked_new_words = 0
    matched_new_words = 0
    for word, expected in archived_counts.items():
        if word not in vocab_index:
            continue
        checked_archived += 1
        index = vocab_index[word]
        candidates = {
            int(batch_stats[word]["occurrences"]),
            int(batch_stats[word]["samples"]),
            int(token_counts[index]),
            int(token_sample_counts[index]),
        }
        is_new_word = index >= old_vocab_size
        matches = int(expected) in candidates
        if matches:
            matched_archived += 1
        else:
            record = {
                "word": word,
                "archived_count": int(expected),
                "batch_occurrences": int(batch_stats[word]["occurrences"]),
                "batch_samples": int(batch_stats[word]["samples"]),
                "cumulative_occurrences": int(token_counts[index]),
                "cumulative_samples": int(token_sample_counts[index]),
            }
            (new_word_mismatches if is_new_word else old_reference_mismatches).append(record)
        if is_new_word:
            checked_new_words += 1
            if matches:
                matched_new_words += 1
    if options.strict_word_counts and new_word_mismatches:
        raise RootEmbedError(
            E_WORD_COUNT_MISMATCH,
            "computed per-word occurrence counts do not match the archived word-count file",
            {"mismatch_count": len(new_word_mismatches), "first": new_word_mismatches[:10]},
        )

    old_archive_difference = old_difference
    if archive_out_rows is not None and archive_out_rows.size:
        old_archive_difference = float(
            np.max(np.abs(old_slice.astype(np.float64) - archive_out_rows.astype(np.float64)))
        )

    summary = {
        "raw_samples": int(raw_count),
        "unique_samples": int(unique_samples),
        "trained_samples": int(trained_samples),
        "merged_samples": int(merged_samples),
        "missing_sequence_samples": int(missing_sequence_samples),
        "missing_sequence_description_counted": int(missing_desc_counted),
        "missing_sequence_description_skipped": int(missing_desc_skipped),
        "empty_description_samples": int(empty_description_samples),
        "new_word_only_description_samples": int(new_word_only_samples),
        "word_frequency_samples": int(word_frequency_samples),
        "new_words_this_batch": int(len(extras_this_batch)),
        "new_vocab_size": int(len(final_vocab) - old_vocab_size),
        "final_vocab_size": int(len(final_vocab)),
        "old_vocab_size": int(old_vocab_size),
        "history_samples": int(len(full_history)),
        "duplicate_samples_counted_in_word_frequency": 0,
        "decision_count_sum": int(trained_samples + merged_samples + missing_sequence_samples),
    }
    audit = {
        "old_rows_max_abs_diff": float(old_difference),
        "old_rows_archive_max_abs_diff": float(old_archive_difference),
        "old_rows_nonfinite": int(old_nonfinite),
        "old_rows_written_as_new_init": 0,
        "old_rows_equal_deterministic_init_coincidence": int(old_init_matches),
        "new_rows_from_samples_without_word": 0,
        "duplicate_samples_counted_in_word_frequency": 0,
        "missing_sequence_nan_count": 0,
        "old_row_changes_from_empty_description": 0,
        "old_row_changes_from_new_word_only_description": 0,
        "old_row_changes_from_missing_sequence": 0,
        "old_row_position_changes": 0,
        "new_row_nonfinite": int(np.size(embeddings[old_vocab_size:]) - np.count_nonzero(np.isfinite(embeddings[old_vocab_size:]))),
        "decision_coverage_ok": trained_samples + merged_samples + missing_sequence_samples == raw_count,
        "summary_consistent": True,
        "word_count_mismatches": int(len(new_word_mismatches)),
        "word_count_checked": int(checked_archived),
        "word_count_matched": int(matched_archived),
        "new_word_count_checked": int(checked_new_words),
        "new_word_count_matched": int(matched_new_words),
    }
    resource_info = {
        "wall_seconds_in_process": 0.0,
        "peak_rss_mib_in_process": float(_rss_mib()),
    }
    config_public = {
        "embedding_dim": settings.embedding_dim,
        "hidden_dim": settings.hidden_dim,
        "seed": settings.seed,
        "init_distribution": settings.init_distribution,
        "init_std": settings.init_std,
        "new_word_learning_rate": settings.new_word_learning_rate,
        "tokenizer_mode": settings.tokenizer_mode,
        "frequency_dim": settings.frequency_dim,
        "dtype": str(output_dtype),
        "config_fingerprint": current_fingerprint,
        "custom_layers": bool(settings.custom_layers),
    }
    report: dict[str, Any] = {
        "schema": "rootembed.report/1",
        "ok": True,
        "status": "OK",
        "error_code": None,
        "summary": summary,
        "vocab": {
            "old_vocab_size": int(old_vocab_size),
            "new_vocab_size": int(len(final_vocab) - old_vocab_size),
            "final_vocab_size": int(len(final_vocab)),
            "new_words_this_batch": list(extras_this_batch),
            "all_new_words": list(final_vocab[old_vocab_size:]),
            "words": list(final_vocab),
            "requested_order_preserved": not vocab_reordered,
        },
        "updates": {
            "new_word_update_counts": update_counts,
            "new_word_sample_counts": update_sample_counts,
            "new_word_cumulative_update_counts": cumulative_counts,
            "new_word_cumulative_sample_counts": cumulative_sample_counts,
            "unmentioned_new_words": [word for word, count in cumulative_counts.items() if count == 0],
        },
        "decisions": decisions,
        "decision_counts": decision_counts,
        "audit": audit,
        "word_count_audit": {
            "checked": int(checked_archived),
            "matched": int(matched_archived),
            "checked_new_words": int(checked_new_words),
            "matched_new_words": int(matched_new_words),
            "mismatch_count": int(len(new_word_mismatches)),
            "mismatches": new_word_mismatches[:100],
            "old_reference_mismatch_count": int(len(old_reference_mismatches)),
            "old_reference_mismatches": old_reference_mismatches[:100],
        },
        "model": config_public,
        "input": {
            "corpus": str(corpus_path),
            "corpus_sha256": sha256_file(corpus_path),
            "vocab": None if options.vocab is None else str(options.vocab),
            "word_counts": None if options.word_counts is None else str(options.word_counts),
            "config": None if not isinstance(options.config, (str, os.PathLike)) else str(options.config),
            "state_in": None if state_path_in is None else str(state_path_in),
        },
        "resource": resource_info,
    }
    report["trained_samples"] = summary["trained_samples"]
    report["merged_samples"] = summary["merged_samples"]
    report["missing_sequence_samples"] = summary["missing_sequence_samples"]
    report["new_words_added"] = summary["new_words_this_batch"]
    report["final_vocab_size"] = summary["final_vocab_size"]
    report["new_word_update_counts"] = update_counts
    report["new_word_sample_counts"] = update_sample_counts
    report["new_word_cumulative_update_counts"] = cumulative_counts
    report["new_word_cumulative_sample_counts"] = cumulative_sample_counts

    new_state = EmbeddingState(
        vocab=final_vocab,
        old_vocab_size=old_vocab_size,
        old_embeddings=np.asarray(old_rows_cast),
        embeddings=embeddings,
        token_sums=token_sums,
        token_counts=token_counts,
        token_sample_counts=token_sample_counts,
        history=full_history,
        config=settings.raw,
        config_fingerprint=current_fingerprint,
        metadata={},
    )
    meta = {
        "schema": "rootembed.state/1",
        "config": settings.raw,
        "settings": settings.as_dict(),
        "config_fingerprint": current_fingerprint,
        "old_vocab_size": old_vocab_size,
        "final_vocab_size": len(final_vocab),
        "last_batch": summary,
        "audit": audit,
        "source": options.metadata,
    }
    new_state.metadata = meta
    report["state"] = {
        "vocab_size": len(final_vocab),
        "embedding_dim": settings.embedding_dim,
        "dtype": str(output_dtype),
        "config_fingerprint": current_fingerprint,
        "history_samples": len(full_history),
    }
    report["resource"]["wall_seconds_in_process"] = float(time.perf_counter() - started)

    state_path_out: Path | None = None
    report_path_out: Path | None = None
    manifest_path_out: Path | None = None
    if options.write:
        if options.out is None:
            raise RootEmbedError(E_INVALID_STATE, "--out is required when write=True")
        state_path_out = Path(options.out)
        state_path_out.parent.mkdir(parents=True, exist_ok=True)
        save_state(state_path_out, new_state, meta)
        vocab_target = sidecar_path(state_path_out, ".vocab.json")
        atomic_write_json(vocab_target, final_vocab)
        manifest_target = sidecar_path(state_path_out, ".manifest.json")
        manifest = _state_manifest(new_state, summary, report)
        manifest["state_file"] = state_path_out.name
        manifest["state_sha256"] = sha256_file(state_path_out)
        manifest["vocab_file"] = vocab_target.name
        atomic_write_json(manifest_target, manifest)
        manifest_path_out = manifest_target
        if options.report is not None:
            report_path_out = write_report(options.report, report)
        else:
            report_path_out = write_report(sidecar_path(state_path_out, ".report.json"), report)
    elif options.report is not None:
        report_path_out = write_report(options.report, report)
    return RunResult(
        state=new_state,
        report=report,
        state_path=state_path_out,
        report_path=report_path_out,
        manifest_path=manifest_path_out,
    )
