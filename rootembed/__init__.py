"""Append-only continual embedding maintenance for field-root observations.

The public API intentionally stays small.  ``run_batch`` performs one complete
transactional continuation step; ``verify_state`` checks the resulting state
against the frozen archive and the per-sample decisions in the report.
"""

from .engine import BatchOptions, RunResult, run_batch
from .errors import RootEmbedError
from .verify import VerificationResult, verify_state

__all__ = [
    "BatchOptions",
    "RunResult",
    "RootEmbedError",
    "VerificationResult",
    "run_batch",
    "verify_state",
]

__version__ = "1.0.0"
