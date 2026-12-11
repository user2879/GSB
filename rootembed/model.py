from __future__ import annotations

import hashlib
import math
from dataclasses import dataclass, field
from typing import Any, Iterable

import numpy as np

from .errors import E_INVALID_CONFIG, RootEmbedError
from .io import canonical_json


def _first(config: dict[str, Any], names: Iterable[str], default: Any = None) -> Any:
    for name in names:
        if name in config and config[name] is not None:
            return config[name]
    return default


def _as_int(value: Any, name: str, default: int) -> int:
    if value is None:
        return default
    try:
        result = int(value)
    except Exception as exc:
        raise RootEmbedError(E_INVALID_CONFIG, f"{name} must be an integer") from exc
    if result <= 0:
        raise RootEmbedError(E_INVALID_CONFIG, f"{name} must be positive")
    return result


def _as_float(value: Any, name: str, default: float) -> float:
    if value is None:
        return default
    try:
        return float(value)
    except Exception as exc:
        raise RootEmbedError(E_INVALID_CONFIG, f"{name} must be numeric") from exc


@dataclass
class ModelSettings:
    raw: dict[str, Any]
    embedding_dim: int
    hidden_dim: int
    seed: int = 20261211
    init_std: float = 0.02
    init_distribution: str = "normal"
    new_word_learning_rate: float = 1.0
    sequence_scale: float = 1.0
    feature_dim: int = 10
    frequency_dim: int = 8
    frequency_vocab: list[str] = field(default_factory=list)
    tokenizer_mode: str = "auto"
    tokenizer_pattern: str | None = None
    lowercase: bool = False
    custom_layers: list[dict[str, Any]] = field(default_factory=list)
    dtype: str = "float32"

    @classmethod
    def from_dict(cls, config: dict[str, Any] | None, *, inferred_dim: int | None = None) -> "ModelSettings":
        raw = dict(config or {})
        if not raw and inferred_dim is None:
            raise RootEmbedError(E_INVALID_CONFIG, "model config is required")
        sequence_cfg = raw.get("sequence_encoder", raw.get("encoder", {}))
        if not isinstance(sequence_cfg, dict):
            sequence_cfg = {}
        embedding_cfg = raw.get("embedding", raw.get("embeddings", {}))
        if not isinstance(embedding_cfg, dict):
            embedding_cfg = {}
        tokenizer_cfg = raw.get("tokenizer", {})
        if not isinstance(tokenizer_cfg, dict):
            tokenizer_cfg = {}
        embedding_dim = _as_int(
            _first(
                raw,
                ("embedding_dim", "embedding_size", "dim", "d_model", "hidden_size", "n_embd", "word_dim"),
                _first(
                    sequence_cfg,
                    ("output_dim", "embedding_dim", "dim"),
                    _first(embedding_cfg, ("embedding_dim", "dim"), None),
                ),
            ),
            "embedding_dim",
            inferred_dim or 64,
        )
        if inferred_dim is not None and embedding_dim != inferred_dim:
            raise RootEmbedError(
                E_INVALID_CONFIG,
                "configured embedding_dim does not match the archived embedding rows",
                {"embedding_dim": embedding_dim, "archive_dim": inferred_dim},
            )
        hidden_dim = _as_int(
            _first(raw, ("hidden_dim", "hidden_size", "ff_dim"), _first(sequence_cfg, ("hidden_dim",), None)),
            "hidden_dim",
            embedding_dim,
        )
        seed_value = _first(raw, ("seed", "random_seed", "torch_seed"), 20261211)
        try:
            seed = int(seed_value)
        except Exception as exc:
            raise RootEmbedError(E_INVALID_CONFIG, "seed must be an integer") from exc
        if seed < 0:
            raise RootEmbedError(E_INVALID_CONFIG, "seed must be non-negative")
        init_std = _as_float(
            _first(raw, ("init_std", "initialization_std", "new_token_init_std", "initializer_range"), 0.02),
            "init_std",
            0.02,
        )
        distribution = str(
            _first(raw, ("init_distribution", "initialization"), "normal")
        ).lower()
        if distribution not in {"normal", "uniform"}:
            raise RootEmbedError(E_INVALID_CONFIG, "init_distribution must be normal or uniform")
        lr = _as_float(
            _first(raw, ("new_word_learning_rate", "new_token_learning_rate", "embedding_lr", "lr"), 1.0),
            "new_word_learning_rate",
            1.0,
        )
        if not 0.0 < lr <= 1.0:
            raise RootEmbedError(E_INVALID_CONFIG, "new_word_learning_rate must be in (0, 1]")
        scale = _as_float(_first(raw, ("sequence_scale", "value_scale"), 1.0), "sequence_scale", 1.0)
        if scale <= 0:
            raise RootEmbedError(E_INVALID_CONFIG, "sequence_scale must be positive")
        frequency_dim = _as_int(
            _first(raw, ("frequency_dim", "freq_dim"), _first(sequence_cfg, ("frequency_dim",), 8)),
            "frequency_dim",
            8,
        )
        frequency_vocab_raw = _first(raw, ("frequency_vocab", "frequency_classes", "freq_vocab"), [])
        if isinstance(frequency_vocab_raw, dict):
            frequency_vocab = [str(item) for item in frequency_vocab_raw.keys()]
        elif isinstance(frequency_vocab_raw, (list, tuple)):
            frequency_vocab = [str(item) for item in frequency_vocab_raw]
        else:
            frequency_vocab = []
        feature_dim = _as_int(
            _first(sequence_cfg, ("input_dim", "feature_dim"), _first(raw, ("feature_dim",), 10)),
            "feature_dim",
            10,
        )
        custom_layers = _extract_custom_layers(raw, sequence_cfg)
        if custom_layers:
            expected_input = int(np.asarray(custom_layers[0]["weight"]).shape[0])
            feature_dim = expected_input - frequency_dim
            if feature_dim <= 0:
                raise RootEmbedError(
                    E_INVALID_CONFIG,
                    "custom encoder input is smaller than the frequency feature block",
                )
            output_dim = int(np.asarray(custom_layers[-1]["weight"]).shape[1])
            if output_dim != embedding_dim:
                raise RootEmbedError(
                    E_INVALID_CONFIG,
                    "custom encoder output does not match embedding_dim",
                    {"encoder_output": output_dim, "embedding_dim": embedding_dim},
                )
        dtype = str(_first(raw, ("dtype", "float_dtype", "torch_dtype"), "float32")).lower()
        if dtype.startswith("torch."):
            dtype = dtype.split(".", 1)[1]
        if dtype in {"float", "float32", "f32"}:
            dtype = "float32"
        elif dtype in {"double", "float64", "f64"}:
            dtype = "float64"
        else:
            raise RootEmbedError(E_INVALID_CONFIG, "only float32/float64 embedding state is supported")
        return cls(
            raw=raw,
            embedding_dim=embedding_dim,
            hidden_dim=hidden_dim,
            seed=seed,
            init_std=init_std,
            init_distribution=distribution,
            new_word_learning_rate=lr,
            sequence_scale=scale,
            feature_dim=feature_dim,
            frequency_dim=frequency_dim,
            frequency_vocab=frequency_vocab,
            tokenizer_mode=str(
                _first(tokenizer_cfg, ("mode", "kind"), _first(raw, ("tokenizer_mode",), "auto"))
            ),
            tokenizer_pattern=_first(tokenizer_cfg, ("pattern", "regex"), _first(raw, ("tokenizer_pattern",), None)),
            lowercase=bool(_first(tokenizer_cfg, ("lowercase",), _first(raw, ("lowercase",), False))),
            custom_layers=custom_layers,
            dtype=dtype,
        )

    def as_dict(self) -> dict[str, Any]:
        return {
            "embedding_dim": self.embedding_dim,
            "hidden_dim": self.hidden_dim,
            "seed": self.seed,
            "init_std": self.init_std,
            "init_distribution": self.init_distribution,
            "new_word_learning_rate": self.new_word_learning_rate,
            "sequence_scale": self.sequence_scale,
            "feature_dim": self.feature_dim,
            "frequency_dim": self.frequency_dim,
            "frequency_vocab": self.frequency_vocab,
            "tokenizer_mode": self.tokenizer_mode,
            "tokenizer_pattern": self.tokenizer_pattern,
            "lowercase": self.lowercase,
            "dtype": self.dtype,
        }


def _extract_custom_layers(raw: dict[str, Any], sequence_cfg: dict[str, Any]) -> list[dict[str, Any]]:
    candidate = None
    for source in (sequence_cfg, raw):
        for key in ("layers", "linear_layers", "mlp_layers"):
            if key in source:
                candidate = source[key]
                break
        if candidate is not None:
            break
    if candidate is None:
        weights = sequence_cfg.get("weights", raw.get("encoder_weights"))
        if isinstance(weights, dict) and weights:
            if "layers" in weights:
                candidate = weights["layers"]
            elif {"w1", "w2"}.issubset(weights):
                candidate = [
                    {"weight": weights["w1"], "bias": weights.get("b1"), "activation": "tanh"},
                    {"weight": weights["w2"], "bias": weights.get("b2"), "activation": "tanh"},
                ]
    if candidate is None:
        return []
    if not isinstance(candidate, (list, tuple)):
        raise RootEmbedError(E_INVALID_CONFIG, "encoder layers must be a sequence")
    layers: list[dict[str, Any]] = []
    for index, item in enumerate(candidate):
        if not isinstance(item, dict):
            raise RootEmbedError(E_INVALID_CONFIG, f"encoder layer {index} must be an object")
        weight = item.get("weight", item.get("w", item.get("W")))
        bias = item.get("bias", item.get("b", item.get("B")))
        if weight is None:
            raise RootEmbedError(E_INVALID_CONFIG, f"encoder layer {index} has no weight")
        weight_array = np.asarray(weight, dtype=np.float64)
        if weight_array.ndim != 2:
            raise RootEmbedError(E_INVALID_CONFIG, f"encoder layer {index} weight must be 2D")
        if bias is None:
            bias_array = np.zeros(weight_array.shape[1], dtype=np.float64)
        else:
            bias_array = np.asarray(bias, dtype=np.float64).reshape(-1)
        if bias_array.shape[0] != weight_array.shape[1]:
            raise RootEmbedError(E_INVALID_CONFIG, f"encoder layer {index} bias has wrong size")
        activation = str(item.get("activation", item.get("act", "tanh"))).lower()
        layers.append(
            {
                "weight": weight_array,
                "bias": bias_array,
                "activation": activation,
            }
        )
    for index in range(1, len(layers)):
        if layers[index - 1]["weight"].shape[1] != layers[index]["weight"].shape[0]:
            raise RootEmbedError(E_INVALID_CONFIG, "encoder layer dimensions do not chain")
    return layers


class SequenceEncoder:
    """Frozen deterministic sequence-to-state encoder used by continual updates."""

    def __init__(self, settings: ModelSettings):
        self.settings = settings
        if settings.custom_layers:
            self.layers = [
                {
                    "weight": np.asarray(layer["weight"], dtype=np.float64),
                    "bias": np.asarray(layer["bias"], dtype=np.float64),
                    "activation": layer["activation"],
                }
                for layer in settings.custom_layers
            ]
        else:
            rng = np.random.Generator(np.random.PCG64(settings.seed))
            input_dim = settings.feature_dim + settings.frequency_dim
            hidden_dim = settings.hidden_dim
            layers = []
            for fan_in, fan_out, activation in (
                (input_dim, hidden_dim, "tanh"),
                (hidden_dim, settings.embedding_dim, "tanh"),
            ):
                limit = math.sqrt(6.0 / max(1, fan_in + fan_out))
                weight = rng.uniform(-limit, limit, size=(fan_in, fan_out)).astype(np.float64)
                bias = np.zeros(fan_out, dtype=np.float64)
                layers.append({"weight": weight, "bias": bias, "activation": activation})
            self.layers = layers
        self.fingerprint = self._fingerprint()

    def _fingerprint(self) -> str:
        digest = hashlib.sha256()
        digest.update(
            canonical_json(
                {
                    "embedding_dim": self.settings.embedding_dim,
                    "feature_dim": self.settings.feature_dim,
                    "frequency_dim": self.settings.frequency_dim,
                    "frequency_vocab": self.settings.frequency_vocab,
                    "sequence_scale": self.settings.sequence_scale,
                    "tokenizer_mode": self.settings.tokenizer_mode,
                    "tokenizer_pattern": self.settings.tokenizer_pattern,
                    "lowercase": self.settings.lowercase,
                    "layers": [
                        {
                            "weight": layer["weight"].tolist(),
                            "bias": layer["bias"].tolist(),
                            "activation": layer["activation"],
                        }
                        for layer in self.layers
                    ],
                }
            ).encode("utf-8")
        )
        return digest.hexdigest()

    def encode(
        self,
        values: np.ndarray,
        valid_mask: np.ndarray,
        *,
        present: bool,
        frequency_tag: str,
    ) -> np.ndarray:
        features = self._features(values, valid_mask, present=present, frequency_tag=frequency_tag)
        hidden = features
        for layer in self.layers:
            hidden = hidden @ layer["weight"] + layer["bias"]
            hidden = _activate(hidden, layer["activation"])
        hidden = np.asarray(hidden, dtype=np.float64).reshape(-1)
        if hidden.shape[0] != self.settings.embedding_dim:
            raise RootEmbedError(E_INVALID_CONFIG, "encoder produced the wrong embedding dimension")
        if not np.all(np.isfinite(hidden)):
            raise RootEmbedError(E_INVALID_CONFIG, "encoder produced non-finite values")
        return hidden

    def _features(
        self,
        values: np.ndarray,
        valid_mask: np.ndarray,
        *,
        present: bool,
        frequency_tag: str,
    ) -> np.ndarray:
        scale = self.settings.sequence_scale
        base = np.zeros(10, dtype=np.float64)
        values = np.asarray(values, dtype=np.float64).reshape(-1)
        valid_mask = np.asarray(valid_mask, dtype=bool).reshape(-1)
        if values.shape[0] != valid_mask.shape[0]:
            raise RootEmbedError(E_INVALID_CONFIG, "sequence and mask length differ")
        valid = values[valid_mask & np.isfinite(values)]
        total = max(1, values.shape[0])
        missing_ratio = 1.0 - (valid.shape[0] / total)
        if present and valid.shape[0] > 0:
            index = np.linspace(0.0, 1.0, valid.shape[0], dtype=np.float64)
            centered = index - index.mean()
            denominator = float(np.dot(centered, centered))
            slope = float(np.dot(centered, valid - valid.mean()) / denominator) if denominator > 0 else 0.0
            delta = np.diff(valid) if valid.shape[0] > 1 else np.asarray([0.0])
            raw = np.asarray(
                [
                    valid.mean(),
                    valid.std(ddof=0),
                    valid[0],
                    valid[-1],
                    float(np.mean(np.abs(delta))),
                    slope,
                    valid.min(),
                    valid.max(),
                    float(valid.max() - valid.min()),
                    float(valid.shape[0] / 512.0),
                ],
                dtype=np.float64,
            )
            base[:] = np.tanh(raw / scale)
            base[0:8] = np.clip(base[0:8], -1.0, 1.0)
            base[8] = min(1.0, max(0.0, base[8]))
            base[9] = min(1.0, max(0.0, base[9]))
        else:
            base[9] = 1.0
        base[8] = min(1.0, max(0.0, missing_ratio))
        if self.settings.feature_dim != base.shape[0]:
            if self.settings.feature_dim < base.shape[0]:
                base = base[: self.settings.feature_dim]
            else:
                base = np.concatenate([base, np.zeros(self.settings.feature_dim - base.shape[0])])
        frequency = self._frequency_features(frequency_tag)
        return np.concatenate([base, frequency])

    def _frequency_features(self, frequency_tag: str) -> np.ndarray:
        dim = self.settings.frequency_dim
        value = str(frequency_tag)
        vocab = self.settings.frequency_vocab
        if vocab and len(vocab) <= dim and value in vocab:
            result = np.zeros(dim, dtype=np.float64)
            result[vocab.index(value)] = 1.0
            return result
        digest = hashlib.sha256(value.encode("utf-8")).digest()
        result = np.empty(dim, dtype=np.float64)
        for index in range(dim):
            byte = digest[index % len(digest)]
            phase = (index + 1) * 0.6180339887498949
            result[index] = math.sin((byte + 1) * 0.09765625 + phase)
        return result


def _activate(value: np.ndarray, activation: str) -> np.ndarray:
    if activation in {"none", "linear", "identity"}:
        return value
    if activation == "tanh":
        return np.tanh(value)
    if activation == "relu":
        return np.maximum(value, 0.0)
    if activation in {"gelu", "silu", "swish"}:
        if activation == "gelu":
            return 0.5 * value * (1.0 + np.tanh(math.sqrt(2.0 / math.pi) * (value + 0.044715 * value**3)))
        return value / (1.0 + np.exp(-np.clip(value, -60.0, 60.0)))
    raise RootEmbedError(E_INVALID_CONFIG, f"unsupported encoder activation: {activation}")


def deterministic_token_init(token: str, settings: ModelSettings) -> np.ndarray:
    digest = hashlib.sha256(f"{settings.seed}\x1f{token}".encode("utf-8")).digest()
    seed = int.from_bytes(digest[:8], "little", signed=False)
    rng = np.random.Generator(np.random.PCG64(seed))
    dim = settings.embedding_dim
    if settings.init_distribution == "uniform":
        return rng.uniform(-settings.init_std, settings.init_std, size=dim).astype(np.float64)
    return rng.normal(0.0, settings.init_std, size=dim).astype(np.float64)


def updated_new_rows(
    vocab: list[str],
    old_vocab_size: int,
    token_sums: np.ndarray,
    token_counts: np.ndarray,
    settings: ModelSettings,
) -> np.ndarray:
    rows = np.empty((len(vocab), settings.embedding_dim), dtype=np.float64)
    lr = settings.new_word_learning_rate
    for index in range(old_vocab_size, len(vocab)):
        init = deterministic_token_init(vocab[index], settings)
        count = int(token_counts[index])
        if count > 0:
            mean = np.asarray(token_sums[index], dtype=np.float64) / float(count)
            row = (1.0 - lr) * init + lr * mean
        else:
            row = init
        rows[index] = row
    return rows


def model_config_fingerprint(settings: ModelSettings, encoder: SequenceEncoder) -> str:
    return hashlib.sha256(
        (canonical_json(settings.as_dict()) + "\x1f" + encoder.fingerprint).encode("utf-8")
    ).hexdigest()
