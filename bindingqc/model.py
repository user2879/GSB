"""Fixed-weight, forward-only multi-task binding-defect model.

Every defect class is an independent sigmoid head (multi-label): one leaf may
trigger several classes, no class, or be abstained.  Deformation sequences are
projected onto a fixed orthogonal defect-channel bank; the masked mean of each
channel is a score that one fixed linear head decodes per class.  Because the
channel rows are mutually orthonormal, each class is driven by its own score,
which keeps multi-label co-occurrence independent and reproducible.

The batch path and the single-record reference path share identical per-leaf
mask semantics, so batch size, record order and long/short mixing never move a
decision.
"""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
from typing import Any, Iterable, Sequence

import numpy as np

from .schema import LeafRecord, json_safe, sha256_file


DEFAULT_CLASS_NAMES = (
    "fold_corner",
    "page_tear",
    "loose_binding",
    "cover_warp",
    "wrinkle",
    "stain_margin",
    "trim_misalign",
    "sew_gap",
    "glue_bleed",
    "spine_crack",
)
DEFAULT_CLASS_NAMES_ZH = (
    "折角",
    "撕裂",
    "装帧松动",
    "封皮翘曲",
    "褶皱",
    "书口污渍",
    "裁切错位",
    "针脚脱线",
    "胶渍洇渗",
    "书脊开裂",
)


class ModelConfigError(ValueError):
    """Raised for a malformed or modified fixed model."""


def _get(raw: dict[str, Any], name: str, default: Any = None) -> Any:
    if name in raw:
        return raw[name]
    model = raw.get("model")
    if isinstance(model, dict) and name in model:
        return model[name]
    return default


def weights_digest(weights: dict[str, np.ndarray]) -> str:
    digest = hashlib.sha256()
    for name in sorted(weights):
        array = np.ascontiguousarray(weights[name])
        digest.update(name.encode("utf-8"))
        digest.update(str(array.dtype).encode("ascii"))
        digest.update(str(array.shape).encode("ascii"))
        digest.update(array.tobytes())
    return digest.hexdigest()


def _channel_bank(num_classes: int, seed: int) -> np.ndarray:
    """Fixed orthonormal defect-channel basis rows of length ``num_classes``."""

    rng = np.random.default_rng(int(seed) + 1729)
    raw = rng.normal(0.0, 1.0, (num_classes, num_classes))
    orthonormal, _ = np.linalg.qr(raw.T)
    basis = orthonormal.T  # rows mutually orthonormal
    basis = basis / np.linalg.norm(basis, axis=1, keepdims=True)
    return np.asarray(basis, dtype=np.float64)


def build_weights(seed: int, feature_dim: int, hidden_dim: int, num_classes: int) -> dict[str, np.ndarray]:
    """Build small deterministic weights once; inference never mutates them."""

    if feature_dim < 1 or hidden_dim < 1 or not (8 <= num_classes <= 14):
        raise ModelConfigError(
            "feature_dim and hidden_dim must be positive; num_classes must lie in [8, 14]"
        )
    rng = np.random.default_rng(int(seed))
    # Feature projection operates on the two raw deformation descriptors.
    w1 = rng.normal(0.0, 1.0 / np.sqrt(2), (2, hidden_dim))
    b1 = rng.normal(0.0, 0.10, (hidden_dim,))
    # The head consumes pooled projected descriptors plus the independent
    # defect-channel scores; each class is decoded by its own fixed row.
    head_dim = hidden_dim + num_classes
    w2 = np.zeros((head_dim, num_classes), dtype=np.float64)
    channel_scale = 2.0
    for class_index in range(num_classes):
        w2[hidden_dim + class_index, class_index] = channel_scale
    # Small fixed cross-terms from the projected descriptors keep the head from
    # being a pure diagonal lookup while remaining tiny against channel_scale.
    descriptor_block = rng.normal(0.0, 0.02 / np.sqrt(hidden_dim), (hidden_dim, num_classes))
    w2[:hidden_dim, :] = descriptor_block
    # A fixed negative bias parks the resting (near-zero signal) point inside
    # the abstain region; active channel scores push classes above threshold.
    b2 = np.full(num_classes, -1.0, dtype=np.float64)
    return {
        "w1": np.asarray(w1, dtype=np.float64),
        "b1": np.asarray(b1, dtype=np.float64),
        "w2": np.asarray(w2, dtype=np.float64),
        "b2": np.asarray(b2, dtype=np.float64),
    }


def save_weights(path: str | Path, weights: dict[str, np.ndarray]) -> None:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    np.savez(
        path,
        w1=np.asarray(weights["w1"], dtype=np.float64),
        b1=np.asarray(weights["b1"], dtype=np.float64),
        w2=np.asarray(weights["w2"], dtype=np.float64),
        b2=np.asarray(weights["b2"], dtype=np.float64),
    )


@dataclass(frozen=True)
class ModelConfig:
    path: Path
    model_id: str
    weights_path: Path
    weights_sha256: str | None
    expected_weights_digest: str | None
    feature_dim: int
    hidden_dim: int
    num_classes: int
    class_names: tuple[str, ...]
    class_names_zh: tuple[str, ...]
    seed: int
    min_valid_steps: int
    defect_threshold: float
    abstain_threshold: float
    logit_margin: float
    data_scale: float
    raw: dict[str, Any]

    def architecture_dict(self) -> dict[str, Any]:
        return {
            "model_id": self.model_id,
            "architecture": "orthogonal-channel-projection -> masked-mean-pool -> multi-task-sigmoid-heads",
            "multi_task": True,
            "activation": "independent_sigmoid_per_class",
            "feature_dim": self.feature_dim,
            "hidden_dim": self.hidden_dim,
            "num_classes": self.num_classes,
            "class_names": list(self.class_names),
            "class_names_zh": list(self.class_names_zh),
            "min_valid_steps": self.min_valid_steps,
            "defect_threshold": self.defect_threshold,
            "abstain_threshold": self.abstain_threshold,
            "logit_margin": self.logit_margin,
            "data_scale": self.data_scale,
            "forward_only": True,
            "weights_sha256": self.weights_sha256,
            "weights_digest": self.expected_weights_digest,
        }


def load_config(path: str | Path, *, verify_weights: bool = True) -> ModelConfig:
    path = Path(path)
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ModelConfigError(f"cannot read model config {path}: {exc}") from exc
    if not isinstance(raw, dict):
        raise ModelConfigError("model config root must be an object")

    schema_version = int(_get(raw, "schema_version", 1))
    if schema_version != 1:
        raise ModelConfigError(f"unsupported schema_version: {schema_version}")

    model_id = str(_get(raw, "model_id", "bindingqc-fixed-v1"))
    feature_dim = int(_get(raw, "feature_dim", 6))
    hidden_dim = int(_get(raw, "hidden_dim", 16))
    names_raw = _get(raw, "class_names", DEFAULT_CLASS_NAMES)
    if not isinstance(names_raw, (list, tuple)):
        raise ModelConfigError("class_names must be a list")
    class_names = tuple(str(name) for name in names_raw)
    names_zh_raw = _get(raw, "class_names_zh", DEFAULT_CLASS_NAMES_ZH[: len(class_names)])
    class_names_zh = tuple(str(name) for name in names_zh_raw)
    num_classes = int(_get(raw, "num_classes", len(class_names)))
    if not (8 <= num_classes <= 14):
        raise ModelConfigError("num_classes must lie in [8, 14]")
    if len(class_names) != num_classes or len(class_names_zh) != num_classes:
        raise ModelConfigError("class name lists must match num_classes")
    if len(set(class_names)) != num_classes:
        raise ModelConfigError("class_names must be unique")
    reserved = {"no_defect", "abstain", "undecidable"}
    if reserved.intersection(class_names):
        raise ModelConfigError(f"reserved labels cannot be model classes: {reserved}")

    seed = int(_get(raw, "seed", 20261211))
    min_valid_steps = int(_get(raw, "min_valid_steps", 2))
    if min_valid_steps < 2:
        raise ModelConfigError("min_valid_steps must be at least 2")
    defect_threshold = float(_get(raw, "defect_threshold", 0.5))
    abstain_threshold = float(_get(raw, "abstain_threshold", 0.35))
    logit_margin = float(_get(raw, "logit_margin", 0.8))
    data_scale = float(_get(raw, "data_scale", 10.0))
    if not (0.0 < defect_threshold < 1.0):
        raise ModelConfigError("defect_threshold must lie in (0, 1)")
    if not (0.0 < abstain_threshold <= defect_threshold):
        raise ModelConfigError("abstain_threshold must lie in (0, defect_threshold]")
    if logit_margin <= 0.0:
        raise ModelConfigError("logit_margin must be positive")
    if not np.isfinite(data_scale) or data_scale <= 0.0:
        raise ModelConfigError("data_scale must be finite and positive")

    weights_name = str(_get(raw, "weights_path", "weights.npz"))
    weights_path = (path.parent / weights_name).resolve()
    weights_sha256 = _get(raw, "weights_sha256")
    expected_digest = _get(raw, "weights_digest")
    if verify_weights:
        if not weights_path.exists():
            raise ModelConfigError(f"fixed weights file does not exist: {weights_path}")
        if weights_sha256 is not None and sha256_file(weights_path) != str(weights_sha256):
            raise ModelConfigError("fixed weights file hash does not match model config")
        with np.load(weights_path, allow_pickle=False) as payload:
            loaded = {name: np.asarray(payload[name]) for name in payload.files}
        expected_shapes = {
            "w1": (2, hidden_dim),
            "b1": (hidden_dim,),
            "w2": (hidden_dim + num_classes, num_classes),
            "b2": (num_classes,),
        }
        for name, shape in expected_shapes.items():
            if name not in loaded or loaded[name].shape != shape:
                raise ModelConfigError(
                    f"weights array {name!r} has shape {loaded.get(name, None)!r}, expected {shape}"
                )
        if expected_digest is not None and weights_digest(loaded) != str(expected_digest):
            raise ModelConfigError("fixed weights content digest does not match model config")

    return ModelConfig(
        path=path,
        model_id=model_id,
        weights_path=weights_path,
        weights_sha256=None if weights_sha256 is None else str(weights_sha256),
        expected_weights_digest=None if expected_digest is None else str(expected_digest),
        feature_dim=feature_dim,
        hidden_dim=hidden_dim,
        num_classes=num_classes,
        class_names=class_names,
        class_names_zh=class_names_zh,
        seed=seed,
        min_valid_steps=min_valid_steps,
        defect_threshold=defect_threshold,
        abstain_threshold=abstain_threshold,
        logit_margin=logit_margin,
        data_scale=data_scale,
        raw=raw,
    )


def write_model_config(
    model_dir: str | Path,
    *,
    seed: int = 20261211,
    feature_dim: int = 6,
    hidden_dim: int = 16,
    class_names: Sequence[str] = DEFAULT_CLASS_NAMES,
    class_names_zh: Sequence[str] = DEFAULT_CLASS_NAMES_ZH,
    defect_threshold: float = 0.5,
    abstain_threshold: float = 0.35,
    logit_margin: float = 0.8,
    data_scale: float = 10.0,
) -> ModelConfig:
    model_dir = Path(model_dir)
    model_dir.mkdir(parents=True, exist_ok=True)
    config_path = model_dir / "model_config.json"
    weights_path = model_dir / "weights.npz"
    weights = build_weights(seed, feature_dim, hidden_dim, len(class_names))
    save_weights(weights_path, weights)
    payload = {
        "schema_version": 1,
        "model_id": f"bindingqc-fixed-{seed}",
        "architecture": "orthogonal-channel-projection -> masked-mean-pool -> multi-task-sigmoid-heads",
        "multi_task": True,
        "forward_only": True,
        "weights_path": weights_path.name,
        "weights_sha256": sha256_file(weights_path),
        "weights_digest": weights_digest(weights),
        "seed": int(seed),
        "feature_dim": int(feature_dim),
        "hidden_dim": int(hidden_dim),
        "num_classes": len(class_names),
        "class_names": list(class_names),
        "class_names_zh": list(class_names_zh),
        "min_valid_steps": 2,
        "defect_threshold": float(defect_threshold),
        "abstain_threshold": float(abstain_threshold),
        "logit_margin": float(logit_margin),
        "data_scale": float(data_scale),
        "mask_semantics": {
            "normalisation": "per-leaf, valid positions only",
            "channel_pooling": "masked mean of orthogonal defect channels",
            "padding": "excluded before projection and pooling",
            "missing": "excluded from every statistic",
        },
    }
    config_path.write_text(
        json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    return load_config(config_path)


def _sigmoid(logits: np.ndarray) -> np.ndarray:
    positive = logits >= 0
    exp_negative = np.exp(-np.abs(logits))
    return np.where(positive, 1.0 / (1.0 + exp_negative), exp_negative / (1.0 + exp_negative))


class MultiTaskBindingModel:
    """Immutable forward-only multi-task model shared by both inference paths."""

    def __init__(self, config: ModelConfig, weights: dict[str, np.ndarray]):
        self.config = config
        self.w1 = np.array(weights["w1"], dtype=np.float64, copy=True)
        self.b1 = np.array(weights["b1"], dtype=np.float64, copy=True)
        self.w2 = np.array(weights["w2"], dtype=np.float64, copy=True)
        self.b2 = np.array(weights["b2"], dtype=np.float64, copy=True)
        for array in (self.w1, self.b1, self.w2, self.b2):
            array.flags.writeable = False
        self.channel_basis = _channel_bank(config.num_classes, config.seed)
        self.channel_basis.setflags(write=False)
        self._basis_cache: dict[int, np.ndarray] = {}

    @classmethod
    def from_config(cls, config: ModelConfig) -> "MultiTaskBindingModel":
        with np.load(config.weights_path, allow_pickle=False) as payload:
            weights = {name: np.asarray(payload[name]) for name in payload.files}
        return cls(config, weights)

    def scaled_copy(self, factor: float) -> "MultiTaskBindingModel":
        """Return a copy whose every weight array is multiplied by ``factor``."""

        factor = float(factor)
        if not np.isfinite(factor) or factor <= 0.0:
            raise ModelConfigError("weight scale factor must be finite and positive")
        scaled = {
            "w1": self.w1 * factor,
            "b1": self.b1 * factor,
            "w2": self.w2 * factor,
            "b2": self.b2 * factor,
        }
        return MultiTaskBindingModel(self.config, scaled)

    # ------------------------------------------------------------------
    # Per-leaf masked feature construction.
    # ------------------------------------------------------------------

    def _masked_stats(self, values: np.ndarray, valid: np.ndarray) -> tuple[float, float, np.ndarray]:
        count = int(valid.sum(dtype=np.int64))
        safe_count = max(count, 1)
        masked_values = np.where(valid, values, 0.0)
        mean_raw = float(masked_values[valid].sum() / safe_count)
        centered = np.where(valid, masked_values - mean_raw, 0.0)
        variance = float((centered * centered * valid).sum() / safe_count)
        std_raw = float(np.sqrt(max(variance, 0.0)))
        std_safe = std_raw if std_raw > 1e-12 else 1.0
        z = np.where(valid, centered / std_safe, 0.0)
        return mean_raw, std_raw, z

    def _channel_scores(self, values: np.ndarray, valid: np.ndarray) -> np.ndarray:
        """Masked matched-filter scores against the orthogonal channel bank."""

        count = max(int(valid.sum(dtype=np.int64)), 1)
        masked_values = np.where(valid, values, 0.0)
        basis = self._masked_basis(values.shape[0], valid)
        valid_values = masked_values[valid]
        energy = (basis * basis).sum(axis=1)
        matched = basis @ valid_values
        safe_energy = np.where(energy > 1e-12, energy, 1.0)
        return matched / safe_energy

    def _resampled_basis(self, length: int) -> np.ndarray:
        """Return K orthonormal rows of exactly ``length`` columns.

        For short sequences (length < num_classes) a K-by-L matrix cannot have
        fully independent rows, so rows are orthogonalised via SVD on the
        transpose and zero-padded; the masked matched filter still recovers
        each channel score without cross-talk among the available directions.
        """

        cached = self._basis_cache.get(length)
        if cached is not None:
            return cached
        if length <= 0:
            empty = np.zeros((self.config.num_classes, 0), dtype=np.float64)
            self._basis_cache[length] = empty
            return empty
        source = self.channel_basis
        source_positions = np.linspace(0.0, 1.0, source.shape[1])
        target_positions = np.linspace(0.0, 1.0, length)
        resampled = np.stack(
            [np.interp(target_positions, source_positions, row) for row in source]
        )
        # Orthonormalise columns (length directions), then transpose back to K rows.
        orthonormal, _ = np.linalg.qr(resampled.T)  # length x min(K, length)
        unit_columns = orthonormal.T  # min(K, length) x length, rows unit norm
        result = np.zeros((self.config.num_classes, length), dtype=np.float64)
        rank = min(self.config.num_classes, length)
        result[:rank] = unit_columns[:rank]
        self._basis_cache[length] = result
        return result

    def _masked_basis(self, length: int, valid: np.ndarray) -> np.ndarray:
        """Orthonormal channel rows restricted to the valid position subspace.

        Padded and missing positions are dropped before orthogonalisation, so
        the masked matched filter keeps the defect-channel scores independent
        regardless of where the invalid positions sit.
        """

        basis = self._resampled_basis(length)[:, :length]
        restricted = basis[:, valid]
        orthonormal = np.zeros_like(restricted)
        for index in range(restricted.shape[0]):
            vector = restricted[index].copy()
            for previous in range(index):
                vector = vector - (vector @ orthonormal[previous]) * orthonormal[previous]
            norm = float(np.linalg.norm(vector))
            if norm > 1e-9:
                orthonormal[index] = vector / norm
        return orthonormal

    def _head_row(
        self, values: np.ndarray, valid: np.ndarray
    ) -> tuple[np.ndarray, float, float, np.ndarray]:
        mean_raw, std_raw, z = self._masked_stats(values, valid)
        descriptors = np.stack(
            [np.where(valid, z, 0.0), np.where(valid, values / self.config.data_scale, 0.0)],
            axis=1,
        )
        projected = np.tanh(descriptors @ self.w1 + self.b1)
        count = max(int(valid.sum(dtype=np.int64)), 1)
        pooled_hidden = (projected * valid[:, None].astype(np.float64)).sum(axis=0) / count
        channel_scores = self._channel_scores(values, valid)
        head_row = np.concatenate([pooled_hidden, channel_scores])
        return head_row, mean_raw, std_raw, channel_scores

    def _head_rows_batched(
        self,
        values: np.ndarray,
        valid: np.ndarray,
        records: Sequence[LeafRecord],
    ) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        batch_size, max_length = values.shape
        counts = valid.sum(axis=1, dtype=np.int64)
        safe_counts = np.maximum(counts, 1).astype(np.float64)
        masked_values = np.where(valid, values, 0.0)
        sums = (masked_values * valid).sum(axis=1, dtype=np.float64)
        mean_raw = sums / safe_counts
        centered = np.where(valid, masked_values - mean_raw[:, None], 0.0)
        variances = (centered * centered * valid).sum(axis=1, dtype=np.float64) / safe_counts
        std_raw = np.sqrt(np.maximum(variances, 0.0))
        std_safe = np.where(std_raw > 1e-12, std_raw, 1.0)
        z = np.where(valid, centered / std_safe[:, None], 0.0)

        descriptors = np.stack(
            [z, np.where(valid, masked_values / self.config.data_scale, 0.0)], axis=2
        )
        flattened = descriptors.reshape(batch_size * max_length, 2)
        projected = np.tanh(flattened @ self.w1 + self.b1).reshape(
            batch_size, max_length, self.config.hidden_dim
        )
        mask3 = valid[:, :, None].astype(np.float64, copy=False)
        pooled_hidden = (projected * mask3).sum(axis=1, dtype=np.float64) / safe_counts[:, None]

        # Each leaf uses the basis resampled to its own (unpadded) length so
        # that padded slots never enter the matched filter or its normaliser.
        channel_scores = np.zeros((batch_size, self.config.num_classes), dtype=np.float64)
        for row, record in enumerate(records):
            length = record.length
            if length == 0 or record.valid_steps < self.config.min_valid_steps:
                continue
            row_valid = valid[row, :length]
            row_basis = self._masked_basis(length, row_valid)
            row_values = masked_values[row, :length][row_valid]
            energy = (row_basis * row_basis).sum(axis=1)
            matched = row_basis @ row_values
            safe_energy = np.where(energy > 1e-12, energy, 1.0)
            channel_scores[row] = matched / safe_energy

        head_rows = np.concatenate([pooled_hidden, channel_scores], axis=1)
        return head_rows, mean_raw, std_raw

    def _decide(self, probabilities: np.ndarray) -> dict[str, Any]:
        defect_mask = probabilities >= self.config.defect_threshold
        triggered = [
            {
                "class_index": int(index),
                "class_name": self.config.class_names[index],
                "class_name_zh": self.config.class_names_zh[index],
                "probability": float(probabilities[index]),
            }
            for index in np.flatnonzero(defect_mask)
        ]
        max_probability = float(np.max(probabilities)) if probabilities.size else 0.0
        if triggered:
            disposition = "defect"
            reason = "class_probability_at_or_above_defect_threshold"
        elif max_probability < self.config.abstain_threshold:
            disposition = "abstain"
            reason = "all_class_probabilities_below_abstain_threshold"
        else:
            disposition = "no_defect"
            reason = "no_class_reaches_defect_threshold_and_max_above_abstain_threshold"
        return {
            "disposition": disposition,
            "reason": reason,
            "triggered": triggered,
            "defect_mask": defect_mask,
            "max_probability": max_probability,
        }

    def _format_result(
        self,
        record: LeafRecord,
        probabilities: np.ndarray | None,
        mean_raw: float | None,
        std_raw: float | None,
        *,
        batch_index: int | None,
        batch_size: int | None,
    ) -> dict[str, Any]:
        result = record.to_identity_dict()
        valid_steps = record.valid_steps
        result.update(
            {
                "position_count": record.length,
                "valid_steps": valid_steps,
                "ignored_invalid_positions": record.invalid_steps,
                "invalid_positions_counted": 0,
                "truncated_positions": 0,
                "substituted_positions": 0,
                "sample_weight": float(record.sample_weight),
                "pooled_value": None if mean_raw is None else float(mean_raw),
                "std_value": None if std_raw is None else float(std_raw),
                "batch_index": batch_index,
                "batch_size": batch_size,
            }
        )
        if valid_steps < self.config.min_valid_steps:
            result.update(
                {
                    "disposition": "abstain",
                    "status": "abstain",
                    "decision_reason": "insufficient_valid_steps",
                    "probabilities": [],
                    "class_probabilities": {},
                    "triggered_classes": [],
                    "triggered_class_indices": [],
                    "num_triggered": 0,
                    "max_probability": 0.0,
                    "confidence": 0.0,
                }
            )
            return result

        decision = self._decide(probabilities)
        probability_list = [float(value) for value in probabilities.tolist()]
        class_probabilities = {
            self.config.class_names[index]: probability_list[index]
            for index in range(self.config.num_classes)
        }
        result.update(
            {
                "disposition": decision["disposition"],
                "status": decision["disposition"],
                "decision_reason": decision["reason"],
                "probabilities": probability_list,
                "class_probabilities": class_probabilities,
                "triggered_classes": [item["class_name"] for item in decision["triggered"]],
                "triggered_class_indices": [item["class_index"] for item in decision["triggered"]],
                "num_triggered": len(decision["triggered"]),
                "max_probability": decision["max_probability"],
                "confidence": decision["max_probability"],
            }
        )
        return result

    def infer_batch(
        self, records: Sequence[LeafRecord], *, batch_index: int | None = None
    ) -> list[dict[str, Any]]:
        """Run one padded batch with every padded/missing slot masked out."""

        if not records:
            return []
        batch_size = len(records)
        max_length = max(1, max(record.length for record in records))
        values = np.zeros((batch_size, max_length), dtype=np.float64)
        valid = np.zeros((batch_size, max_length), dtype=bool)
        for row, record in enumerate(records):
            length = record.length
            if length:
                values[row, :length] = record.values
                valid[row, :length] = record.valid
        values = np.where(valid, values, 0.0)

        head_rows, mean_raw, std_raw = self._head_rows_batched(values, valid, records)
        logits = head_rows @ self.w2 + self.b2
        probabilities = _sigmoid(logits)

        results: list[dict[str, Any]] = []
        for row, record in enumerate(records):
            if record.valid_steps < self.config.min_valid_steps:
                results.append(
                    self._format_result(
                        record, None, None, None,
                        batch_index=batch_index, batch_size=batch_size,
                    )
                )
            else:
                results.append(
                    self._format_result(
                        record,
                        probabilities[row],
                        float(mean_raw[row]),
                        float(std_raw[row]),
                        batch_index=batch_index,
                        batch_size=batch_size,
                    )
                )
        return results

    def infer_single_reference(self, record: LeafRecord) -> dict[str, Any]:
        """Independent no-padding path used as the archived single-record reference."""

        if record.valid_steps < self.config.min_valid_steps:
            return self._format_result(
                record, None, None, None, batch_index=None, batch_size=None
            )
        head_row, mean_raw, std_raw, _ = self._head_row(record.values, record.valid)
        logits = head_row @ self.w2 + self.b2
        probabilities = _sigmoid(logits)
        return self._format_result(
            record, probabilities, mean_raw, std_raw,
            batch_index=None, batch_size=None,
        )

    def infer_many_reference(self, records: Iterable[LeafRecord]) -> list[dict[str, Any]]:
        return [self.infer_single_reference(record) for record in records]

    # ------------------------------------------------------------------
    # Gradient norm of a fixed deterministic multi-task objective.
    # The target is the model's own thresholded decision, so the objective is
    # independent of batching/order.  Sample weights are normalised globally
    # (sum to one), making the norm invariant to a common sample-weight rescale.
    # ------------------------------------------------------------------

    def _objective_inputs(
        self, record: LeafRecord
    ) -> tuple[np.ndarray, np.ndarray, np.ndarray] | None:
        if record.valid_steps < self.config.min_valid_steps:
            return None
        head_row, _, _, _ = self._head_row(record.values, record.valid)
        logits = head_row @ self.w2 + self.b2
        probabilities = _sigmoid(logits)
        target = (probabilities >= self.config.defect_threshold).astype(np.float64)
        return head_row, probabilities, target

    def gradient_contribution(
        self, record: LeafRecord, normalised_weight: float
    ) -> dict[str, np.ndarray] | None:
        prepared = self._objective_inputs(record)
        if prepared is None:
            return None
        head_row, probabilities, target = prepared
        delta = (normalised_weight / self.config.num_classes) * (probabilities - target)
        grad_w2 = np.outer(head_row, delta)
        grad_b2 = delta.copy()
        grad_head = self.w2 @ delta
        grad_pooled = grad_head[: self.config.hidden_dim]
        return {"w2": grad_w2, "b2": grad_b2, "pooled": grad_pooled}

    def feature_gradient_contribution(
        self, record: LeafRecord, normalised_weight: float, grad_pooled: np.ndarray
    ) -> dict[str, np.ndarray] | None:
        """Gradient w.r.t. w1/b1 via the masked tanh descriptor projection."""

        if record.valid_steps < self.config.min_valid_steps:
            return None
        values = record.values
        valid = record.valid
        count = max(int(valid.sum(dtype=np.int64)), 1)
        _, _, z = self._masked_stats(values, valid)
        masked_values = np.where(valid, values, 0.0)
        descriptors = np.stack(
            [np.where(valid, z, 0.0), np.where(valid, masked_values / self.config.data_scale, 0.0)],
            axis=1,
        )
        pre_activation = descriptors @ self.w1 + self.b1
        projected = np.tanh(pre_activation)
        grad_projected = np.zeros_like(projected)
        grad_projected[valid] = grad_pooled / count
        grad_pre = grad_projected * (1.0 - projected * projected)
        grad_w1 = descriptors.T @ grad_pre
        grad_b1 = grad_pre.sum(axis=0)
        return {"w1": grad_w1, "b1": grad_b1}


def result_for_json(result: dict[str, Any]) -> dict[str, Any]:
    return json_safe(result)
