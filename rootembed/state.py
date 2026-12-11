from __future__ import annotations

import json
from dataclasses import dataclass, field
from typing import Any

import numpy as np


@dataclass
class History:
    """Canonical first-submission history.

    Only one entry exists for every ``(plant_id, observation_batch)`` key.  The
    context vector is stored so later vocabulary growth can re-tokenize the
    historical description without having to encode the growth sequence again.
    """

    plant_ids: np.ndarray = field(default_factory=lambda: np.empty(0, dtype=object))
    batch_ids: np.ndarray = field(default_factory=lambda: np.empty(0, dtype=object))
    sample_ids: np.ndarray = field(default_factory=lambda: np.empty(0, dtype=object))
    descriptions: np.ndarray = field(default_factory=lambda: np.empty(0, dtype=object))
    tokens_json: np.ndarray = field(default_factory=lambda: np.empty(0, dtype=object))
    frequency_tags: np.ndarray = field(default_factory=lambda: np.empty(0, dtype=object))
    missing_sequence: np.ndarray = field(default_factory=lambda: np.empty(0, dtype=bool))
    description_present: np.ndarray = field(default_factory=lambda: np.empty(0, dtype=bool))
    source_index: np.ndarray = field(default_factory=lambda: np.empty(0, dtype=np.int64))
    contexts: np.ndarray = field(default_factory=lambda: np.empty((0, 0), dtype=np.float32))

    def __len__(self) -> int:
        return int(self.contexts.shape[0])

    @property
    def dim(self) -> int:
        return int(self.contexts.shape[1]) if self.contexts.ndim == 2 else 0

    def keys(self) -> list[str]:
        return [f"{p}\x1f{b}" for p, b in zip(self.plant_ids, self.batch_ids)]

    def append(
        self,
        *,
        plant_id: str,
        batch_id: str,
        sample_id: str,
        description: str,
        tokens: list[str] | None,
        frequency_tag: str,
        missing_sequence: bool,
        description_present: bool,
        source_index: int,
        context: np.ndarray,
    ) -> None:
        old_len = len(self)
        new_context = np.asarray(context, dtype=np.float64).reshape(1, -1)
        if old_len == 0 or self.contexts.size == 0:
            self.contexts = new_context.astype(np.float32, copy=False)
        else:
            if self.contexts.shape[1] != new_context.shape[1]:
                raise ValueError("history context dimension changed")
            self.contexts = np.concatenate(
                [self.contexts, new_context.astype(np.float32, copy=False)], axis=0
            )
        self.plant_ids = np.append(self.plant_ids, np.asarray(plant_id, dtype=object))
        self.batch_ids = np.append(self.batch_ids, np.asarray(batch_id, dtype=object))
        self.sample_ids = np.append(self.sample_ids, np.asarray(sample_id, dtype=object))
        self.descriptions = np.append(self.descriptions, np.asarray(description, dtype=object))
        self.tokens_json = np.append(
            self.tokens_json,
            np.asarray("" if tokens is None else json.dumps(tokens, ensure_ascii=False), dtype=object),
        )
        self.frequency_tags = np.append(
            self.frequency_tags, np.asarray(frequency_tag, dtype=object)
        )
        self.missing_sequence = np.append(
            self.missing_sequence, np.asarray(bool(missing_sequence), dtype=bool)
        )
        self.description_present = np.append(
            self.description_present, np.asarray(bool(description_present), dtype=bool)
        )
        self.source_index = np.append(
            self.source_index, np.asarray(int(source_index), dtype=np.int64)
        )

    def truncate(self, length: int) -> "History":
        if length < 0 or length > len(self):
            raise ValueError("invalid history truncation")
        return History(
            plant_ids=self.plant_ids[:length],
            batch_ids=self.batch_ids[:length],
            sample_ids=self.sample_ids[:length],
            descriptions=self.descriptions[:length],
            tokens_json=self.tokens_json[:length],
            frequency_tags=self.frequency_tags[:length],
            missing_sequence=self.missing_sequence[:length],
            description_present=self.description_present[:length],
            source_index=self.source_index[:length],
            contexts=self.contexts[:length].copy(),
        )


@dataclass
class EmbeddingState:
    vocab: list[str]
    old_vocab_size: int
    old_embeddings: np.ndarray
    embeddings: np.ndarray
    token_sums: np.ndarray
    token_counts: np.ndarray
    token_sample_counts: np.ndarray
    history: History
    config: dict[str, Any]
    config_fingerprint: str
    metadata: dict[str, Any] = field(default_factory=dict)

    @property
    def dim(self) -> int:
        return int(self.embeddings.shape[1])

    @property
    def new_vocab_size(self) -> int:
        return len(self.vocab) - self.old_vocab_size

    def token_to_row(self) -> dict[str, int]:
        return {word: index for index, word in enumerate(self.vocab)}

