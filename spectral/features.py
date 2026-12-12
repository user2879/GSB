"""Mask-aware feature extraction and inference.

Every statistic is computed strictly over the points flagged valid by the
per-point mask. Invalid points are never substituted with zero and counted,
which is what made padding-heavy batches collapse onto one side class in the
old implementation.

Inference is evaluated one window at a time with plain element-wise NumPy
ops: no BLAS kernel is selected based on batch shape, so the floating-point
reduction order for a given window is identical whether it sits alone, at the
head of a batch, in the middle, or in a tail batch. Batching only amortizes
I/O and Python overhead; it cannot change any answer.
"""

import numpy as np

from .frozen_model import FrozenModel, N_FEATURES


def _features_for_window(values, model: FrozenModel):
    n = values.size
    if n == 0:
        base = np.zeros(4, dtype=np.float64)
        pos_frac = 0.0
        mean_abs = 0.0
    else:
        mean = values.sum() / n
        delta = values - mean
        std = np.sqrt((delta * delta).sum() / n)
        base = np.array(
            [mean, std, values.min(), values.max()], dtype=np.float64
        )
        pos_frac = float((values > 0.0).sum()) / n
        mean_abs = np.abs(values).sum() / n
    projected = base @ model.basis
    return np.concatenate(
        [projected, base, np.array([pos_frac, mean_abs])]
    )


def compute_features(x: np.ndarray, mask: np.ndarray):
    """Vectorized masked core descriptors, kept for diagnostics/tests."""
    x = np.asarray(x, dtype=np.float64)
    mask = np.asarray(mask, dtype=bool)
    valid = mask.astype(np.float64)
    n = valid.sum(axis=1)
    safe_n = np.where(n > 0, n, 1.0)

    xv = np.where(mask, x, 0.0)
    mean = xv.sum(axis=1) / safe_n
    delta = np.where(mask, xv - mean[:, None], 0.0)
    var = (delta * delta).sum(axis=1) / safe_n
    std = np.sqrt(np.maximum(var, 0.0))

    mins = np.where(mask, x, np.inf).min(axis=1)
    maxs = np.where(mask, x, -np.inf).max(axis=1)
    mins = np.where(np.isfinite(mins), mins, 0.0)
    maxs = np.where(np.isfinite(maxs), maxs, 0.0)
    pos_frac = ((xv > 0.0) * valid).sum(axis=1) / safe_n
    mean_abs = (np.abs(xv) * valid).sum(axis=1) / safe_n
    return np.stack([mean, std, mins, maxs], axis=1), pos_frac, mean_abs, safe_n


def infer_batch(x: np.ndarray, mask: np.ndarray, model: FrozenModel):
    """Run the frozen discriminator on a stack of windows, row by row.

    Returns (classes, confidence, full_probabilities). Rows with no valid
    points still receive a numeric answer but are flagged and isolated by the
    pipeline layer.
    """
    x = np.asarray(x, dtype=np.float64)
    mask = np.asarray(mask, dtype=bool)
    batch = x.shape[0]
    classes = np.empty(batch, dtype=np.int64)
    confidence = np.empty(batch, dtype=np.float64)
    probs = np.empty((batch, model.centroids.shape[0]), dtype=np.float64)

    for i in range(batch):
        values = x[i][mask[i]]
        feats = _features_for_window(values, model)
        if feats.shape[0] != N_FEATURES:
            raise RuntimeError("feature dimension drift in frozen discriminator")
        dist2 = ((feats[None, :] - model.centroids) ** 2).sum(axis=1)
        logits = model.weights @ feats + model.bias - 0.5 * dist2
        shifted = logits - logits.max()
        exp = np.exp(shifted)
        prob = exp / exp.sum()
        pred = int(prob.argmax())
        classes[i] = pred
        confidence[i] = prob[pred]
        probs[i] = prob
    return classes, confidence, probs


def classify(x: np.ndarray, mask: np.ndarray, model: FrozenModel):
    """Single-window convenience wrapper that reuses the batched path."""
    x = np.asarray(x, dtype=np.float64)
    mask = np.asarray(mask, dtype=bool)
    classes, confidence, probs = infer_batch(
        x[None, :], mask[None, :], model
    )
    return int(classes[0]), float(confidence[0]), probs[0]
