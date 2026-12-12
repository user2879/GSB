"""Fixed-weight keypoint sequence model with deterministic batch semantics."""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
from typing import Any, Sequence

import numpy as np

from .schema import ClipRecord, JOINT_COUNT


DEFAULT_CLASS_NAMES = (
    "hello",
    "thank_you",
    "please",
    "sorry",
    "yes",
    "no",
    "help",
    "wait",
)
DEFAULT_CLASS_NAMES_ZH = ("你好", "谢谢", "请", "抱歉", "是", "否", "帮助", "等待")


class ModelConfigError(ValueError):
    """Raised when the fixed model description or weights are inconsistent."""


def record_content_key(record: ClipRecord) -> bytes:
    digest = hashlib.blake2b(digest_size=20)
    digest.update(str(record.values.shape).encode("ascii"))
    digest.update(memoryview(np.ascontiguousarray(record.values)).cast("B"))
    return digest.digest()


def sha256_file(path: str | Path) -> str:
    digest = hashlib.sha256()
    with Path(path).open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def weights_digest(weights: dict[str, np.ndarray]) -> str:
    digest = hashlib.sha256()
    for name in sorted(weights):
        array = np.ascontiguousarray(weights[name])
        digest.update(name.encode("utf-8"))
        digest.update(str(array.dtype).encode("ascii"))
        digest.update(str(array.shape).encode("ascii"))
        digest.update(array.tobytes())
    return digest.hexdigest()


def _get(raw: dict[str, Any], name: str, default: Any = None) -> Any:
    if name in raw:
        return raw[name]
    model = raw.get("model")
    if isinstance(model, dict) and name in model:
        return model[name]
    return default


def build_weights(seed: int, input_dim: int, hidden_dim: int, num_classes: int) -> dict[str, np.ndarray]:
    if input_dim < 1 or hidden_dim < 1 or num_classes < 2:
        raise ModelConfigError("input_dim and hidden_dim must be positive; num_classes >= 2")
    rng = np.random.default_rng(int(seed))
    w1 = rng.normal(0.0, 1.0 / np.sqrt(input_dim), (input_dim, hidden_dim))
    b1 = rng.normal(0.0, 0.03, (hidden_dim,))
    w2 = rng.normal(0.0, 2.4 / np.sqrt(2 * hidden_dim), (2 * hidden_dim, num_classes))
    b2 = np.linspace(0.9, -0.9, num_classes, dtype=np.float64)
    return {
        "w1": np.asarray(w1, dtype=np.float64),
        "b1": np.asarray(b1, dtype=np.float64),
        "w2": np.asarray(w2, dtype=np.float64),
        "b2": np.asarray(b2, dtype=np.float64),
    }


def save_weights(path: str | Path, weights: dict[str, np.ndarray]) -> None:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    np.savez(path, **{name: np.asarray(weights[name]) for name in sorted(weights)})


def _normalise_weight_names(payload: dict[str, Any]) -> dict[str, np.ndarray]:
    result: dict[str, np.ndarray] = {}
    for raw_name, value in payload.items():
        if not isinstance(value, np.ndarray):
            try:
                value = np.asarray(value)
            except Exception:
                continue
        if value.dtype.kind not in "fiu":
            continue
        name = str(raw_name).removeprefix("module.").replace("-", "_")
        leaf = name.rsplit(".", 1)[-1].lower()
        result[leaf] = value
    aliases = {
        "w1": ("w1", "weight1", "projection_weight", "proj_weight", "fc1_weight", "input_weight"),
        "b1": ("b1", "bias1", "projection_bias", "proj_bias", "fc1_bias", "input_bias"),
        "w2": ("w2", "weight2", "head_weight", "classifier_weight", "fc2_weight", "output_weight"),
        "b2": ("b2", "bias2", "head_bias", "classifier_bias", "fc2_bias", "output_bias"),
    }
    picked: dict[str, np.ndarray] = {}
    for target, names in aliases.items():
        for name in names:
            if name in result:
                picked[target] = result[name]
                break
        if target not in picked:
            suffix_matches = [value for key, value in result.items() if key.endswith(target)]
            if len(suffix_matches) == 1:
                picked[target] = suffix_matches[0]
    missing = [name for name in aliases if name not in picked]
    if missing:
        raise ModelConfigError(f"weights file is missing arrays: {missing}")
    return picked


def load_weight_arrays(path: str | Path) -> dict[str, np.ndarray]:
    weights_path = Path(path)
    if weights_path.suffix.lower() in (".pt", ".pth", ".ckpt"):
        try:
            import torch
        except ImportError as exc:
            raise ModelConfigError("PyTorch weights require an importable torch package") from exc
        try:
            payload = torch.load(weights_path, map_location="cpu", weights_only=True)
        except TypeError:
            payload = torch.load(weights_path, map_location="cpu")
        if isinstance(payload, dict) and "state_dict" in payload:
            payload = payload["state_dict"]
        if not isinstance(payload, dict):
            raise ModelConfigError("PyTorch weights must contain a state dictionary")
        converted: dict[str, np.ndarray] = {}
        for name, value in payload.items():
            if hasattr(value, "detach"):
                value = value.detach().cpu().numpy()
            converted[str(name)] = np.asarray(value)
        return _normalise_weight_names(converted)
    if weights_path.suffix.lower() != ".npz":
        raise ModelConfigError(f"unsupported weights extension: {weights_path.suffix}")
    try:
        with np.load(weights_path, allow_pickle=False) as payload:
            arrays = {str(name): np.asarray(payload[name]) for name in payload.files}
    except (OSError, ValueError) as exc:
        raise ModelConfigError(f"cannot load weights: {exc}") from exc
    return _normalise_weight_names(arrays)


@dataclass(frozen=True)
class ModelConfig:
    path: Path
    model_id: str
    architecture: str
    weights_path: Path
    weights_sha256: str | None
    expected_weights_digest: str | None
    input_dim: int
    hidden_dim: int
    num_classes: int
    class_names: tuple[str, ...]
    class_names_zh: tuple[str, ...]
    input_layout: str
    min_valid_frames: int
    visibility_threshold: float
    adopt_ratio_threshold: float
    numeric_review_delta: float
    seed: int
    weights: dict[str, np.ndarray]
    raw: dict[str, Any]

    def semantic_dict(self) -> dict[str, Any]:
        return {
            "model_id": self.model_id,
            "architecture": self.architecture,
            "input_dim": self.input_dim,
            "hidden_dim": self.hidden_dim,
            "num_classes": self.num_classes,
            "class_names": list(self.class_names),
            "class_names_zh": list(self.class_names_zh),
            "input_layout": self.input_layout,
            "min_valid_frames": self.min_valid_frames,
            "visibility_threshold": self.visibility_threshold,
            "weights_sha256": self.weights_sha256,
            "weights_digest": self.expected_weights_digest,
        }


def _resolve_layout(raw: dict[str, Any], input_dim: int) -> str:
    layout = str(_get(raw, "input_layout", "")).strip().lower()
    if layout:
        aliases = {
            "xyv": "xyv",
            "x_y_visibility": "xyv",
            "coordinates_visibility": "xyv",
            "xy": "xy",
            "xyv_delta": "xyv_delta",
            "xyv_velocity": "xyv_delta",
        }
        if layout not in aliases:
            raise ModelConfigError(f"unsupported input_layout: {layout}")
        return aliases[layout]
    if input_dim == JOINT_COUNT * 2:
        return "xy"
    if input_dim == JOINT_COUNT * 3:
        return "xyv"
    if input_dim == JOINT_COUNT * 5:
        return "xyv_delta"
    raise ModelConfigError(
        "cannot infer input layout; expected input_dim 42, 63 or 105"
    )


def load_config(path: str | Path, *, verify_weights: bool = True) -> ModelConfig:
    config_path = Path(path)
    try:
        raw = json.loads(config_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ModelConfigError(f"cannot read model config {config_path}: {exc}") from exc
    if not isinstance(raw, dict):
        raise ModelConfigError("model config must be a JSON object")
    model_id = str(_get(raw, "model_id", "gesture-action-fixed"))
    architecture = str(
        _get(raw, "architecture", "keypoint-frame-projection -> masked-mean-std-pool -> softmax-head")
    )
    weights_name = str(_get(raw, "weights_path", "weights.npz"))
    weights_path = (config_path.parent / weights_name).resolve()
    class_names_raw = _get(raw, "class_names", list(DEFAULT_CLASS_NAMES))
    if not isinstance(class_names_raw, (list, tuple)):
        raise ModelConfigError("class_names must be a list")
    class_names = tuple(str(name) for name in class_names_raw)
    class_names_zh_raw = _get(raw, "class_names_zh", list(DEFAULT_CLASS_NAMES_ZH[: len(class_names)]))
    if not isinstance(class_names_zh_raw, (list, tuple)):
        raise ModelConfigError("class_names_zh must be a list")
    class_names_zh = tuple(str(name) for name in class_names_zh_raw)
    num_classes = int(_get(raw, "num_classes", len(class_names)))
    if num_classes < 2 or len(class_names) != num_classes or len(class_names_zh) != num_classes:
        raise ModelConfigError("class name lists must match num_classes")
    if len(set(class_names)) != num_classes:
        raise ModelConfigError("class_names must be unique")
    hidden_dim = int(_get(raw, "hidden_dim", 32))
    input_dim = int(_get(raw, "input_dim", _get(raw, "feature_dim", JOINT_COUNT * 3)))
    if input_dim < 1 or hidden_dim < 1:
        raise ModelConfigError("input_dim and hidden_dim must be positive")
    input_layout = _resolve_layout(raw, input_dim)
    min_valid_frames = int(_get(raw, "min_valid_frames", 2))
    visibility_threshold = float(_get(raw, "visibility_threshold", 0.05))
    adopt_ratio_threshold = float(_get(raw, "adopt_ratio_threshold", 0.75))
    numeric_review_delta = float(_get(raw, "numeric_review_delta", 0.02))
    if min_valid_frames < 2:
        raise ModelConfigError("min_valid_frames must be at least 2")
    if not (0.0 <= visibility_threshold < 1.0):
        raise ModelConfigError("visibility_threshold must lie in [0, 1)")
    if not (0.0 < adopt_ratio_threshold <= 1.0):
        raise ModelConfigError("adopt_ratio_threshold must lie in (0, 1]")
    if numeric_review_delta <= 0.0:
        raise ModelConfigError("numeric_review_delta must be positive")

    weights_sha256 = _get(raw, "weights_sha256")
    expected_digest = _get(raw, "weights_digest")
    weights: dict[str, np.ndarray] = {}
    if verify_weights:
        if not weights_path.exists():
            raise ModelConfigError(f"fixed weights file does not exist: {weights_path}")
        if weights_sha256 is not None and sha256_file(weights_path) != str(weights_sha256):
            raise ModelConfigError("fixed weights file hash does not match model config")
        loaded = load_weight_arrays(weights_path)
        loaded_digest = weights_digest(loaded)
        w1 = np.asarray(loaded["w1"], dtype=np.float64)
        b1 = np.asarray(loaded["b1"], dtype=np.float64).reshape(-1)
        w2 = np.asarray(loaded["w2"], dtype=np.float64)
        b2 = np.asarray(loaded["b2"], dtype=np.float64).reshape(-1)
        if w1.ndim != 2:
            raise ModelConfigError("w1 must be a matrix")
        if w1.shape == (hidden_dim, input_dim):
            w1 = w1.T
        elif w1.shape != (input_dim, hidden_dim):
            raise ModelConfigError(
                f"w1 shape {w1.shape} does not match input_dim={input_dim}, hidden_dim={hidden_dim}"
            )
        if b1.shape != (hidden_dim,):
            raise ModelConfigError(f"b1 shape {b1.shape} does not match hidden_dim={hidden_dim}")
        if w2.ndim != 2:
            raise ModelConfigError("w2 must be a matrix")
        if w2.shape in ((num_classes, hidden_dim), (num_classes, 2 * hidden_dim)):
            w2 = w2.T
        if w2.shape not in ((hidden_dim, num_classes), (2 * hidden_dim, num_classes)):
            raise ModelConfigError(
                f"w2 shape {w2.shape} must be (hidden_dim, num_classes) or (2*hidden_dim, num_classes)"
            )
        if b2.shape != (num_classes,):
            raise ModelConfigError(f"b2 shape {b2.shape} does not match num_classes")
        weights = {"w1": w1, "b1": b1, "w2": w2, "b2": b2}
        if expected_digest is not None:
            expected = str(expected_digest)
            if loaded_digest != expected and weights_digest(weights) != expected:
                raise ModelConfigError("fixed weights content digest does not match model config")
    return ModelConfig(
        path=config_path,
        model_id=model_id,
        architecture=architecture,
        weights_path=weights_path,
        weights_sha256=None if weights_sha256 is None else str(weights_sha256),
        expected_weights_digest=None if expected_digest is None else str(expected_digest),
        input_dim=input_dim,
        hidden_dim=hidden_dim,
        num_classes=num_classes,
        class_names=class_names,
        class_names_zh=class_names_zh,
        input_layout=input_layout,
        min_valid_frames=min_valid_frames,
        visibility_threshold=visibility_threshold,
        adopt_ratio_threshold=adopt_ratio_threshold,
        numeric_review_delta=numeric_review_delta,
        seed=int(_get(raw, "seed", 20261211)),
        weights=weights,
        raw=raw,
    )


def write_model_config(
    model_dir: str | Path,
    *,
    seed: int = 20261211,
    hidden_dim: int = 32,
    class_names: Sequence[str] = DEFAULT_CLASS_NAMES,
    class_names_zh: Sequence[str] = DEFAULT_CLASS_NAMES_ZH,
    visibility_threshold: float = 0.05,
    adopt_ratio_threshold: float = 0.75,
    numeric_review_delta: float = 0.02,
) -> ModelConfig:
    model_dir = Path(model_dir)
    model_dir.mkdir(parents=True, exist_ok=True)
    weights_path = model_dir / "weights.npz"
    weights = build_weights(seed, JOINT_COUNT * 3, hidden_dim, len(class_names))
    save_weights(weights_path, weights)
    payload = {
        "schema_version": 1,
        "model_id": f"gesture-action-fixed-{seed}",
        "architecture": "keypoint-frame-projection -> masked-mean-std-pool -> softmax-head",
        "forward_only": True,
        "weights_path": weights_path.name,
        "weights_sha256": sha256_file(weights_path),
        "weights_digest": weights_digest(weights),
        "seed": int(seed),
        "joint_count": JOINT_COUNT,
        "input_dim": JOINT_COUNT * 3,
        "input_layout": "xyv",
        "hidden_dim": int(hidden_dim),
        "num_classes": len(class_names),
        "class_names": list(class_names),
        "class_names_zh": list(class_names_zh),
        "min_valid_frames": 2,
        "visibility_threshold": float(visibility_threshold),
        "adopt_ratio_threshold": float(adopt_ratio_threshold),
        "numeric_review_delta": float(numeric_review_delta),
        "valid_range_semantics": "auto",
        "mask_semantics": {
            "normalisation": "per-clip, visible keypoints in the effective range only",
            "pooling": "masked mean and standard deviation over effective frames only",
            "padding": "never introduced; batches pack exact valid frames",
            "invalid_frames": "cropped before feature construction",
        },
    }
    config_path = model_dir / "model_config.json"
    config_path.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return load_config(config_path)


class FixedGestureModel:
    def __init__(self, config: ModelConfig) -> None:
        self.config = config
        self.w1 = np.array(config.weights["w1"], dtype=np.float64, copy=True)
        self.b1 = np.array(config.weights["b1"], dtype=np.float64, copy=True)
        self.w2 = np.array(config.weights["w2"], dtype=np.float64, copy=True)
        self.b2 = np.array(config.weights["b2"], dtype=np.float64, copy=True)
        for array in (self.w1, self.b1, self.w2, self.b2):
            array.setflags(write=False)
        self.w1_fp16 = self.w1.astype(np.float16)
        self.b1_fp16 = self.b1.astype(np.float16)
        self.w2_fp16 = self.w2.astype(np.float16)
        self.b2_fp16 = self.b2.astype(np.float16)
        for array in (self.w1_fp16, self.b1_fp16, self.w2_fp16, self.b2_fp16):
            array.setflags(write=False)
        self.w1_half_compute = self.w1_fp16.astype(np.float32)
        self.b1_half_compute = self.b1_fp16.astype(np.float32)
        self.w2_half_compute = self.w2_fp16.astype(np.float32)
        self.b2_half_compute = self.b2_fp16.astype(np.float32)
        for array in (
            self.w1_half_compute,
            self.b1_half_compute,
            self.w2_half_compute,
            self.b2_half_compute,
        ):
            array.setflags(write=False)
        self.pooling = "mean-std" if self.w2.shape[0] == 2 * config.hidden_dim else "mean"

    @classmethod
    def from_config(cls, config: ModelConfig) -> "FixedGestureModel":
        return cls(config)

    def _prepare_batch_matrix(
        self,
        records: Sequence[ClipRecord],
        precision: str,
    ) -> tuple[np.ndarray, list[int]]:
        working_dtype = np.float64 if precision == "full" else np.float32
        blocks = [np.asarray(record.values, dtype=working_dtype) for record in records]
        lengths = [int(block.shape[0]) for block in blocks]
        values = np.concatenate(blocks, axis=0)
        frame_count = int(values.shape[0])
        starts = np.concatenate(([0], np.cumsum(lengths[:-1], dtype=np.int64)))
        visibility = np.clip(values[:, :, 2], 0.0, 1.0)
        visible = np.isfinite(values[:, :, :2]).all(axis=2) & (
            visibility >= self.config.visibility_threshold
        )
        coords = np.where(visible[:, :, None], values[:, :, :2], 0.0)
        flat_coords = coords.reshape(frame_count, -1)
        coordinate_counts = np.repeat(visible.astype(working_dtype), 2, axis=1)
        coordinate_sums = np.add.reduceat(flat_coords, starts, axis=0)
        count_sums = np.add.reduceat(coordinate_counts, starts, axis=0)
        centers = coordinate_sums / np.maximum(count_sums, 1.0)
        squared_sums = np.add.reduceat(flat_coords * flat_coords, starts, axis=0)
        variances = np.maximum(squared_sums / np.maximum(count_sums, 1.0) - centers * centers, 0.0)
        scales = np.sqrt(variances)
        scales = np.where(scales < 1e-6, 1.0, scales)
        expanded_centers = np.repeat(centers, lengths, axis=0)
        expanded_scales = np.repeat(scales, lengths, axis=0)
        normalized = (flat_coords - expanded_centers) / expanded_scales
        normalized = normalized.reshape(frame_count, JOINT_COUNT, 2)
        normalized[~visible] = 0.0
        masked_visibility = np.where(visible, visibility, 0.0)
        if self.config.input_layout == "xyv":
            features = np.concatenate((normalized, masked_visibility[:, :, None]), axis=2)
        elif self.config.input_layout == "xy":
            features = normalized
        elif self.config.input_layout == "xyv_delta":
            xyv = np.concatenate((normalized, masked_visibility[:, :, None]), axis=2)
            delta = np.zeros_like(xyv)
            if frame_count > 1:
                delta[1:, :, :2] = xyv[1:, :, :2] - xyv[:-1, :, :2]
                delta[starts] = 0.0
            features = np.concatenate((xyv, delta), axis=2)
        else:
            raise ValueError(f"unsupported input layout: {self.config.input_layout}")
        return np.asarray(features.reshape(frame_count, -1), dtype=working_dtype), lengths

    def infer_batch(self, records: Sequence[ClipRecord], *, precision: str = "full") -> list[dict[str, Any]]:
        if precision not in ("full", "fp16"):
            raise ValueError("precision must be 'full' or 'fp16'")
        output: list[dict[str, Any]] = []
        valid_positions: list[int] = []
        for position, record in enumerate(records):
            if record.undecidable_reason is not None:
                output.append(self._undecidable_result(record))
                continue
            if record.valid_frame_count < self.config.min_valid_frames:
                output.append(self._undecidable_result(record, "below_min_valid_frames"))
                continue
            valid_positions.append(position)
            output.append({})
        if not valid_positions:
            return output
        valid_records = [records[position] for position in valid_positions]
        matrix, lengths = self._prepare_batch_matrix(valid_records, precision)
        compute_dtype = np.float64 if precision == "full" else np.float32
        if precision == "fp16":
            w1 = self.w1_half_compute
            b1 = self.b1_half_compute
            w2 = self.w2_half_compute
            b2 = self.b2_half_compute
        else:
            w1, b1, w2, b2 = self.w1, self.b1, self.w2, self.b2
        matrix = np.asarray(matrix, dtype=compute_dtype)
        hidden = np.tanh(matrix @ w1 + b1)
        starts = np.concatenate(([0], np.cumsum(lengths[:-1], dtype=np.int64)))
        counts = np.asarray(lengths, dtype=compute_dtype)[:, None]
        sums = np.add.reduceat(hidden, starts, axis=0)
        means = sums / counts
        if self.pooling == "mean-std":
            squared_sums = np.add.reduceat(hidden * hidden, starts, axis=0)
            variances = np.maximum(squared_sums / counts - means * means, 0.0)
            descriptor = np.concatenate((means, np.sqrt(variances)), axis=1)
        else:
            descriptor = means
        if precision == "fp16":
            descriptor = np.asarray(descriptor, dtype=np.float16).astype(np.float32)
        logits = descriptor @ w2 + b2
        shifted = logits - np.max(logits, axis=1, keepdims=True)
        exponentials = np.exp(shifted)
        probabilities = exponentials / np.sum(exponentials, axis=1, keepdims=True)
        for row_index, position in enumerate(valid_positions):
            prop = probabilities[row_index]
            class_index = int(np.argmax(prop))
            class_name = self.config.class_names[class_index]
            class_name_zh = self.config.class_names_zh[class_index]
            record = records[position]
            output[position] = self._decidable_result(
                record,
                class_index=class_index,
                class_name=class_name,
                class_name_zh=class_name_zh,
                confidence=float(prop[class_index]),
                probabilities=[float(value) for value in prop],
            )
        seen_content: dict[bytes, int] = {}
        for position in valid_positions:
            key = record_content_key(records[position])
            if key in seen_content:
                output[position] = self._clone_for_record(output[seen_content[key]], records[position])
            else:
                seen_content[key] = position
        return output

    def _clone_for_record(self, result: dict[str, Any], record: ClipRecord) -> dict[str, Any]:
        cloned = dict(result)
        cloned.update(self._base_result(record))
        return cloned

    def _base_result(self, record: ClipRecord) -> dict[str, Any]:
        return {
            "source_index": record.source_index,
            "record_key": record.record_key,
            "clip_id": record.clip_id,
            "session_id": record.session_id,
            "occurrence": record.occurrence,
            "frame_count": record.raw_frame_count,
            "valid_start": record.declared_start,
            "valid_end_exclusive": record.declared_end_exclusive,
            "valid_frame_count": record.valid_frame_count,
            "ignored_invalid_frames": record.ignored_invalid_frames,
        }

    def _undecidable_result(self, record: ClipRecord, reason: str | None = None) -> dict[str, Any]:
        result = self._base_result(record)
        result.update(
            {
                "status": "undecidable",
                "undecidable_reason": reason or record.undecidable_reason or "undecidable",
                "class_index": None,
                "class_name": None,
                "class_name_zh": None,
                "confidence": 0.0,
                "probabilities": None,
                "counted_in_session_distribution": False,
            }
        )
        return result

    def _decidable_result(
        self,
        record: ClipRecord,
        *,
        class_index: int,
        class_name: str,
        class_name_zh: str,
        confidence: float,
        probabilities: list[float],
    ) -> dict[str, Any]:
        result = self._base_result(record)
        result.update(
            {
                "status": "decidable",
                "undecidable_reason": None,
                "class_index": class_index,
                "class_name": class_name,
                "class_name_zh": class_name_zh,
                "confidence": confidence,
                "probabilities": probabilities,
                "counted_in_session_distribution": True,
            }
        )
        return result
