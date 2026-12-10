"""Mask-correct deterministic vibration batch inference."""

import os

# Tiny per-record matrix products do not benefit from BLAS's per-thread
# scratch space.  Limiting these defaults keeps process RSS predictable while
# preserving user-provided overrides.
for _thread_env in (
    "OPENBLAS_NUM_THREADS",
    "OMP_NUM_THREADS",
    "MKL_NUM_THREADS",
    "NUMEXPR_NUM_THREADS",
):
    os.environ.setdefault(_thread_env, "1")

from .model import (
    FixedVibrationModel,
    ModelConfig,
    build_weights,
    load_config,
    weights_digest,
    write_model_config,
)
from .pipeline import (
    compare_results_to_reference,
    load_reference,
    run_pipeline,
    run_records,
    write_reference,
)
from .schema import DeviceRecord, batched, iter_records, parse_record

__all__ = [
    "DeviceRecord",
    "FixedVibrationModel",
    "ModelConfig",
    "batched",
    "build_weights",
    "compare_results_to_reference",
    "iter_records",
    "load_config",
    "load_reference",
    "parse_record",
    "run_pipeline",
    "run_records",
    "weights_digest",
    "write_model_config",
    "write_reference",
]

__version__ = "1.0.0"
