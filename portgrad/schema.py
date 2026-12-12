"""Shared field names and small formatting helpers for portgrad outputs."""

from __future__ import annotations

STATUS_NORMAL = "NORMAL"
STATUS_EMPTY = "EMPTY_MASK"
STATUS_SINGLE = "SINGLE_SAMPLE"
STATUS_REJECTED = "REJECTED"

REASON_LENGTH_ZERO = "LENGTH_ZERO"
REASON_NONFINITE = "NONFINITE_TENSION"
REASON_MISSING_CABLE = "MISSING_CABLE_ID"
REASON_BAD_OFFSETS = "MALFORMED_OFFSETS"
REASON_BAD_LABEL = "INVALID_LABEL"
REASON_EMPTY = "ALL_MASK_INVALID"
REASON_SINGLE = "ONLY_ONE_VALID_SAMPLE"

DISPOSITION_FIRST = "FIRST_OWNER"
DISPOSITION_DUPLICATE = "DUPLICATE"

DUPLICATE_FIRST_COUNTED = "FIRST_OWNER_COUNTED"
DUPLICATE_FIRST_NOT_COUNTED = "FIRST_OWNER_NOT_COUNTED"
DUPLICATE_SUPPRESSED = "DUPLICATE_SUPPRESSED"

WINDOW_FIELDS = (
    "record_id",
    "batch_id",
    "arrival_index",
    "window_id",
    "cable_id",
    "observation_status",
    "dedup_disposition",
    "counted_in_ledger",
    "owner_record_id",
    "owner_batch_id",
    "state",
    "confidence",
    "n_valid",
    "window_length",
    "reason_category",
)

REJECTION_FIELDS = (
    "batch_id",
    "record_id",
    "arrival_index",
    "window_id",
    "cable_id",
    "window_length",
    "n_valid",
    "reason_category",
)

DUPLICATE_FIELDS = (
    "batch_id",
    "record_id",
    "arrival_index",
    "window_id",
    "cable_id",
    "occurrence_rank",
    "disposition",
    "counted_in_ledger",
    "observation_status",
    "owner_batch_id",
    "owner_record_id",
)

CABLE_SUMMARY_FIELDS = (
    "batch_id",
    "cable_id",
    "window_count",
    "valid_window_count",
    "valid_observation_count",
    "hit_count",
    "empty_mask_count",
    "single_sample_count",
    "rejected_window_count",
    "duplicate_window_count",
    "embedding_index_count",
    "embedding_indices",
    "index_contributions",
    "merged_contribution_l1",
    "merged_contribution_l2",
)

AVAILABILITY_FIELDS = (
    "scope",
    "batch_id",
    "cable_id",
    "window_count",
    "valid_window_count",
    "valid_observation_count",
    "unique_index_count",
    "usable",
    "reason_category",
)

BATCH_CABLE_SET_FIELDS = ("batch_id", "cable_id")


def index_fields(dim: int) -> tuple[str, ...]:
    return (
        "batch_id",
        "embedding_index",
        "hit_count",
        *(f"contribution_dim_{k}" for k in range(dim)),
        "contribution_l1",
        "contribution_l2",
    )


def cable_index_fields(dim: int, states: int) -> tuple[str, ...]:
    return (
        "batch_id",
        "cable_id",
        "embedding_index",
        "hit_count",
        *(f"coefficient_state_{k}" for k in range(states)),
        *(f"contribution_dim_{k}" for k in range(dim)),
    )


def float_text(value: float) -> str:
    """Round-trippable text, while making exact zero visually unambiguous."""
    if value == 0.0:
        return "0"
    return format(float(value), ".17g")


def csv_value(value):
    if value is None:
        return ""
    if isinstance(value, float):
        return float_text(value)
    return value


def contribution_l1(vector) -> float:
    return float(sum(abs(float(v)) for v in vector))


def contribution_l2(vector) -> float:
    return float(sum(float(v) * float(v) for v in vector) ** 0.5)


def availability_decision(valid_window_count: int,
                          valid_observation_count: int,
                          unique_index_count: int) -> tuple[int, str]:
    """Return (usable, reason-category).

    The rule is deliberately data-independent: no batch-shape or window-count
    special case may turn a thin evidence set into an available update.
    """
    reasons = []
    if valid_window_count < 8:
        reasons.append("INSUFFICIENT_VALID_WINDOWS")
    if valid_observation_count < 8:
        reasons.append("INSUFFICIENT_VALID_OBSERVATIONS")
    if unique_index_count < 2:
        reasons.append("INSUFFICIENT_INDEX_DIVERSITY")
    if reasons:
        return 0, "|".join(reasons)
    return 1, ""
