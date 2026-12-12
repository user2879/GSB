"""Fixed-structure, fixed-weight plankton spectral window discriminator."""

from .frozen_model import (
    N_FEATURES,
    N_CLASSES,
    build_frozen_model,
    save_model,
    load_model,
)
from .features import compute_features, classify, infer_batch

__all__ = [
    "N_FEATURES",
    "N_CLASSES",
    "build_frozen_model",
    "save_model",
    "load_model",
    "compute_features",
    "classify",
    "infer_batch",
]
