"""Fixed-weight, forward-only model with exact batch/single mask semantics."""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
from typing import Any, Iterable, Sequence

import numpy as np

from .schema import DeviceRecord, json_safe, sha256_file


DEFAULT_CLASS_NAMES = ("normal", "imbalance", "loose_mount", "overheat")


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


def build_weights(seed: int, feature_dim: int, hidden_dim: int, num_states: int) -> dict[str, np.ndarray]:
    """Build small deterministic weights once; inference never mutates them."""

    if feature_dim < 1 or hidden_dim < 1 or num_states < 2:
        raise ModelConfigError("feature_dim and hidden_dim must be positive; num_states >= 2")
    rng = np.random.default_rng(int(seed))
    w1 = rng.normal(0.0, 1.0 / np.sqrt(feature_dim), (feature_dim, hidden_dim))
    b1 = rng.normal(0.0, 0.10, (hidden_dim,))
    head_dim = hidden_dim + 2
    w2 = rng.normal(0.0, 4.0 / np.sqrt(head_dim), (head_dim, num_states))
    # A fixed class prior avoids an accidental all-one-class model while
    # keeping the head decisive enough for the direct/review split.
    b2 = np.linspace(0.8, -0.8, num_states, dtype=np.float64)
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
    num_states: int
    class_names: tuple[str, ...]
    seed: int
    min_valid_cycles: int
    direct_confidence: float
    review_margin: float
    data_scale: float
    raw: dict[str, Any]

    def architecture_dict(self) -> dict[str, Any]:
        return {
            "model_id": self.model_id,
            "architecture": "feature-projection -> masked-mean-pool -> linear-head",
            "feature_dim": self.feature_dim,
            "hidden_dim": self.hidden_dim,
            "num_states": self.num_states,
            "class_names": list(self.class_names),
            "min_valid_cycles": self.min_valid_cycles,
            "direct_confidence": self.direct_confidence,
            "review_margin": self.review_margin,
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

    model_id = str(_get(raw, "model_id", "vibstate-fixed-v1"))
    feature_dim = int(_get(raw, "feature_dim", 6))
    hidden_dim = int(_get(raw, "hidden_dim", 24))
    state_names_raw = _get(raw, "class_names", DEFAULT_CLASS_NAMES)
    if not isinstance(state_names_raw, (list, tuple)):
        raise ModelConfigError("class_names must be a list")
    class_names = tuple(str(name) for name in state_names_raw)
    num_states = int(_get(raw, "num_states", len(class_names)))
    if len(class_names) != num_states:
        raise ModelConfigError("class_names length must equal num_states")
    if len(set(class_names)) != len(class_names):
        raise ModelConfigError("class_names must be unique")
    if "undecidable" in class_names:
        raise ModelConfigError("'undecidable' is reserved and cannot be a model class")

    seed = int(_get(raw, "seed", 20261211))
    min_valid_cycles = int(_get(raw, "min_valid_cycles", 2))
    if min_valid_cycles < 2:
        raise ModelConfigError("min_valid_cycles must be at least 2")
    direct_confidence = float(_get(raw, "direct_confidence", 0.45))
    review_margin = float(_get(raw, "review_margin", 0.05))
    data_scale = float(_get(raw, "data_scale", 10.0))
    if not (0.0 < direct_confidence < 1.0):
        raise ModelConfigError("direct_confidence must lie in (0, 1)")
    if not (0.0 <= review_margin < 1.0):
        raise ModelConfigError("review_margin must lie in [0, 1)")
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
            "w1": (feature_dim, hidden_dim),
            "b1": (hidden_dim,),
            "w2": (hidden_dim + 2, num_states),
            "b2": (num_states,),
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
        num_states=num_states,
        class_names=class_names,
        seed=seed,
        min_valid_cycles=min_valid_cycles,
        direct_confidence=direct_confidence,
        review_margin=review_margin,
        data_scale=data_scale,
        raw=raw,
    )


def write_model_config(
    model_dir: str | Path,
    *,
    seed: int = 20261211,
    feature_dim: int = 6,
    hidden_dim: int = 24,
    class_names: Sequence[str] = DEFAULT_CLASS_NAMES,
    direct_confidence: float = 0.45,
    review_margin: float = 0.05,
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
        "model_id": f"vibstate-fixed-{seed}",
        "architecture": "feature-projection -> masked-mean-pool -> linear-head",
        "forward_only": True,
        "weights_path": weights_path.name,
        "weights_sha256": sha256_file(weights_path),
        "weights_digest": weights_digest(weights),
        "seed": int(seed),
        "feature_dim": int(feature_dim),
        "hidden_dim": int(hidden_dim),
        "num_states": len(class_names),
        "class_names": list(class_names),
        "min_valid_cycles": 2,
        "direct_confidence": float(direct_confidence),
        "review_margin": float(review_margin),
        "data_scale": float(data_scale),
        "mask_semantics": {
            "normalisation": "per-device, valid positions only",
            "pooling": "masked mean over valid positions only",
            "padding": "excluded before projection and pooling",
            "missing": "excluded from every statistic",
        },
    }
    config_path.write_text(
        json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    return load_config(config_path)


def _softmax(logits: np.ndarray) -> np.ndarray:
    shifted = logits - np.max(logits, axis=1, keepdims=True)
    exp_values = np.exp(shifted)
    return exp_values / np.sum(exp_values, axis=1, keepdims=True)


def _decision(record: DeviceRecord, confidence: float, margin: float, config: ModelConfig) -> tuple[str, str]:
    if record.valid_cycles < config.min_valid_cycles:
        return "undecidable", "insufficient_valid_cycles"
    if confidence < config.direct_confidence or margin < config.review_margin:
        return "review", "low_confidence_or_close_classes"
    return "direct", "confidence_and_margin_passed"


class FixedVibrationModel:
    """Immutable forward-only model shared by the batch and reference paths."""

    def __init__(self, config: ModelConfig, weights: dict[str, np.ndarray]):
        self.config = config
        self.w1 = np.array(weights["w1"], dtype=np.float64, copy=True)
        self.b1 = np.array(weights["b1"], dtype=np.float64, copy=True)
        self.w2 = np.array(weights["w2"], dtype=np.float64, copy=True)
        self.b2 = np.array(weights["b2"], dtype=np.float64, copy=True)
        for array in (self.w1, self.b1, self.w2, self.b2):
            array.flags.writeable = False

    @classmethod
    def from_config(cls, config: ModelConfig) -> "FixedVibrationModel":
        with np.load(config.weights_path, allow_pickle=False) as payload:
            weights = {name: np.asarray(payload[name]) for name in payload.files}
        return cls(config, weights)

    def _head(self, pooled_hidden: np.ndarray, mean_raw: np.ndarray, std_raw: np.ndarray) -> np.ndarray:
        head = np.concatenate(
            [
                pooled_hidden,
                (mean_raw / self.config.data_scale)[:, None],
                (std_raw / self.config.data_scale)[:, None],
            ],
            axis=1,
        )
        return head @ self.w2 + self.b2

    def _format_result(
        self,
        record: DeviceRecord,
        pooled_value: float | None,
        probabilities: np.ndarray,
        *,
        batch_index: int | None,
        batch_size: int | None,
    ) -> dict[str, Any]:
        valid_cycles = record.valid_cycles
        if valid_cycles < self.config.min_valid_cycles:
            state: str | None = "undecidable"
            state_index: int | None = None
            confidence = 0.0
            margin = 0.0
            probability_list: list[float] = []
            decision = "undecidable"
            reason = "insufficient_valid_cycles"
        else:
            best_probability = float(np.max(probabilities))
            tied = np.flatnonzero(probabilities >= best_probability - 1e-12)
            best = int(tied[0]) if tied.size else int(np.argmax(probabilities))
            other_probabilities = np.delete(probabilities, best)
            second_probability = float(np.max(other_probabilities)) if other_probabilities.size else best_probability
            state_index = best
            state = self.config.class_names[best]
            confidence = best_probability
            margin = float(best_probability - second_probability)
            probability_list = [float(value) for value in probabilities.tolist()]
            decision, reason = _decision(record, confidence, margin, self.config)

        result = record.to_identity_dict()
        result.update(
            {
                "position_count": record.length,
                "valid_cycles": valid_cycles,
                "valid_positions_used": valid_cycles,
                "ignored_invalid_positions": record.invalid_cycles,
                "invalid_positions_counted": 0,
                "truncated_positions": 0,
                "substituted_positions": 0,
                "pooled_value": None if pooled_value is None else float(pooled_value),
                "state": state,
                "status": state,
                "state_index": state_index,
                "confidence": confidence,
                "confidence_margin": margin,
                "probabilities": probability_list,
                "decision": decision,
                "decision_reason": reason,
                "batch_index": batch_index,
                "batch_size": batch_size,
            }
        )
        return result

    def infer_batch(self, records: Sequence[DeviceRecord], *, batch_index: int | None = None) -> list[dict[str, Any]]:
        """Run one padded batch.

        Every padded/missing slot is removed by the mask before projection,
        pooling, normalisation and confidence calculation.  There is no
        batch-wide mean or standard deviation.
        """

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

        counts = valid.sum(axis=1, dtype=np.int64)
        safe_counts = np.maximum(counts, 1).astype(np.float64)
        sums = (values * valid).sum(axis=1, dtype=np.float64)
        mean_raw = sums / safe_counts
        centered = np.where(valid, values - mean_raw[:, None], 0.0)
        variances = (centered * centered * valid).sum(axis=1, dtype=np.float64) / safe_counts
        std_raw = np.sqrt(np.maximum(variances, 0.0))
        std_raw = np.where(std_raw > 1e-12, std_raw, 1.0)

        z = np.where(valid, centered / std_raw[:, None], 0.0)
        previous_values = np.zeros_like(values)
        previous_values[:, 1:] = values[:, :-1]
        previous_valid = np.zeros_like(valid)
        previous_valid[:, 1:] = valid[:, :-1]
        delta = np.where(valid & previous_valid, values - previous_values, 0.0)

        features = np.zeros((batch_size, max_length, self.config.feature_dim), dtype=np.float64)
        features[..., 0] = z
        features[..., 1] = np.abs(z)
        features[..., 2] = np.where(valid, delta / std_raw[:, None], 0.0)
        features[..., 3] = np.abs(features[..., 2])
        features[..., 4] = np.sign(z)
        features[..., 5] = np.where(valid, values / self.config.data_scale, 0.0)

        flattened = features.reshape(batch_size * max_length, self.config.feature_dim)
        projected = np.tanh(flattened @ self.w1 + self.b1).reshape(
            batch_size, max_length, self.config.hidden_dim
        )
        mask3 = valid[:, :, None].astype(np.float64, copy=False)
        pooled_hidden = (projected * mask3).sum(axis=1, dtype=np.float64) / safe_counts[:, None]
        logits = self._head(pooled_hidden, mean_raw, std_raw)
        probabilities = _softmax(logits)

        pooled_values: list[float | None] = []
        for row, record in enumerate(records):
            pooled_values.append(None if counts[row] == 0 else float(mean_raw[row]))

        return [
            self._format_result(
                record,
                pooled_values[row],
                probabilities[row],
                batch_index=batch_index,
                batch_size=batch_size,
            )
            for row, record in enumerate(records)
        ]

    def infer_single_reference(self, record: DeviceRecord) -> dict[str, Any]:
        """Independent no-padding path used as the legacy single-record reference.

        This path never constructs a padded tensor.  It is deliberately kept
        separate from ``infer_batch`` so a mask regression in either path is
        observable.
        """

        valid_indices = np.flatnonzero(record.valid)
        count = int(valid_indices.shape[0])
        if count == 0:
            probabilities = np.full(self.config.num_states, 1.0 / self.config.num_states)
            return self._format_result(
                record, None, probabilities, batch_index=None, batch_size=None
            )

        x = record.values[valid_indices]
        mean_raw = float(np.mean(x, dtype=np.float64))
        std_raw = float(np.std(x, dtype=np.float64))
        if std_raw <= 1e-12:
            std_raw = 1.0
        z = (x - mean_raw) / std_raw
        delta = np.zeros_like(x)
        for index in range(1, count):
            original_position = int(valid_indices[index])
            previous_position = int(valid_indices[index - 1])
            if previous_position == original_position - 1:
                delta[index] = x[index] - x[index - 1]

        features = np.zeros((count, self.config.feature_dim), dtype=np.float64)
        features[:, 0] = z
        features[:, 1] = np.abs(z)
        features[:, 2] = delta / std_raw
        features[:, 3] = np.abs(features[:, 2])
        features[:, 4] = np.sign(z)
        features[:, 5] = x / self.config.data_scale

        projected = np.tanh(features @ self.w1 + self.b1)
        pooled_hidden = np.mean(projected, axis=0, dtype=np.float64)
        logits = self._head(
            pooled_hidden.reshape(1, -1),
            np.asarray([mean_raw], dtype=np.float64),
            np.asarray([std_raw], dtype=np.float64),
        )[0]
        probabilities = _softmax(logits.reshape(1, -1))[0]
        return self._format_result(
            record,
            mean_raw,
            probabilities,
            batch_index=None,
            batch_size=None,
        )

    def infer_many_reference(self, records: Iterable[DeviceRecord]) -> list[dict[str, Any]]:
        return [self.infer_single_reference(record) for record in records]


def result_for_json(result: dict[str, Any]) -> dict[str, Any]:
    return json_safe(result)
