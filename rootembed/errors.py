from __future__ import annotations

from typing import Any


class RootEmbedError(Exception):
    """A stable business error carrying a machine-readable code."""

    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}

    def as_dict(self) -> dict[str, Any]:
        value: dict[str, Any] = {"code": self.code, "message": self.message}
        if self.details:
            value["details"] = self.details
        return value


E_BATCH_TOO_LARGE = "E_BATCH_TOO_LARGE"
E_INVALID_CORPUS = "E_INVALID_CORPUS"
E_INVALID_CONFIG = "E_INVALID_CONFIG"
E_INVALID_VOCAB = "E_INVALID_VOCAB"
E_INVALID_ARCHIVE = "E_INVALID_ARCHIVE"
E_INVALID_STATE = "E_INVALID_STATE"
E_SEQUENCE_TOO_LONG = "E_SEQUENCE_TOO_LONG"
E_WORD_COUNT_MISMATCH = "E_WORD_COUNT_MISMATCH"
E_OPTIONAL_DEPENDENCY = "E_OPTIONAL_DEPENDENCY"
E_PARITY_MISMATCH = "E_PARITY_MISMATCH"
