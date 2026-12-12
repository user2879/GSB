"""Fixed embedding discriminator and deterministic state inference."""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

import numpy as np


@dataclass(frozen=True)
class FrozenModel:
    embedding: np.ndarray
    projection: np.ndarray
    bias: np.ndarray

    @property
    def vocab_size(self) -> int:
        return int(self.embedding.shape[0])

    @property
    def embedding_dim(self) -> int:
        return int(self.embedding.shape[1])

    @property
    def state_count(self) -> int:
        return int(self.projection.shape[1])


def load_model(path: str | Path) -> FrozenModel:
    with np.load(Path(path), allow_pickle=False) as data:
        embedding = np.asarray(data["embedding"], dtype=np.float64)
        projection = np.asarray(data["projection"], dtype=np.float64)
        bias = np.asarray(data["bias"], dtype=np.float64)
    if embedding.ndim != 2 or projection.ndim != 2 or bias.ndim != 1:
        raise ValueError("invalid frozen model tensor ranks")
    if projection.shape[0] != embedding.shape[1]:
        raise ValueError("projection / embedding dimension mismatch")
    if bias.shape[0] != projection.shape[1]:
        raise ValueError("bias / state dimension mismatch")
    if not (np.isfinite(embedding).all() and np.isfinite(projection).all()
            and np.isfinite(bias).all()):
        raise ValueError("frozen model contains non-finite weights")
    return FrozenModel(embedding, projection, bias)


def softmax(logits: np.ndarray) -> np.ndarray:
    shifted = logits - np.max(logits, axis=-1, keepdims=True)
    exponent = np.exp(shifted)
    return exponent / np.sum(exponent, axis=-1, keepdims=True)


def infer_one_window(model: FrozenModel, indices: np.ndarray,
                     tensions: np.ndarray, mask: np.ndarray,
                     label: int) -> tuple[int, float, np.ndarray]:
    """Canonical one-window inference used by the independent reference.

    Returns state, confidence and the upstream softmax gradient.
    """
    valid = np.asarray(mask, dtype=bool)
    idx = np.asarray(indices, dtype=np.int64)[valid]
    values = np.asarray(tensions, dtype=np.float64)[valid]
    n_valid = int(valid.sum())
    if n_valid < 2:
        raise ValueError("model inference requires at least two valid points")
    weights = np.tanh(values)
    pooled = np.mean(model.embedding[idx] * weights[:, None], axis=0)
    logits = pooled @ model.projection + model.bias
    probs = softmax(logits)
    state = int(np.argmax(probs))
    confidence = float(probs[state])
    diff = probs
    diff[int(label)] -= 1.0
    return state, confidence, diff
