"""The discriminator's structure and weights are fixed at construction time.

Weights are produced once with a fixed RNG seed and persisted; every inference
run loads the identical artifact, so results never depend on batch size or on
the order in which windows happen to arrive.
"""

from dataclasses import dataclass

import numpy as np

N_FEATURES = 8
N_CLASSES = 4
MODEL_SEED = 20261212
MODEL_VERSION = "frozen-1"


@dataclass(frozen=True)
class FrozenModel:
    version: str
    centroids: np.ndarray
    basis: np.ndarray
    weights: np.ndarray
    bias: np.ndarray


def build_frozen_model(seed: int = MODEL_SEED) -> FrozenModel:
    rng = np.random.default_rng(seed)
    # Class centroids live in the masked-feature space, one row per class.
    centroids = rng.normal(0.0, 1.0, size=(N_CLASSES, N_FEATURES))
    # Fixed projection used for the last four contrastive features.
    basis = rng.normal(0.0, 1.0, size=(N_FEATURES // 2, N_FEATURES // 4))
    basis /= np.linalg.norm(basis, axis=0, keepdims=True)
    weights = rng.normal(0.0, 1.0, size=(N_CLASSES, N_FEATURES))
    bias = rng.normal(0.0, 0.1, size=N_CLASSES)
    return FrozenModel(
        version=MODEL_VERSION,
        centroids=centroids.astype(np.float64),
        basis=basis.astype(np.float64),
        weights=weights.astype(np.float64),
        bias=bias.astype(np.float64),
    )


def save_model(model: FrozenModel, path: str) -> None:
    np.savez(
        path,
        version=model.version,
        centroids=model.centroids,
        basis=model.basis,
        weights=model.weights,
        bias=model.bias,
    )


def load_model(path: str) -> FrozenModel:
    with np.load(path) as blob:
        return FrozenModel(
            version=str(blob["version"]),
            centroids=blob["centroids"].astype(np.float64),
            basis=blob["basis"].astype(np.float64),
            weights=blob["weights"].astype(np.float64),
            bias=blob["bias"].astype(np.float64),
        )
