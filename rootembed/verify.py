from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

import numpy as np

from .io import load_archive, load_state, read_json_file, sidecar_path
from .state import EmbeddingState


@dataclass
class VerificationResult:
    ok: bool
    checks: dict[str, bool]
    metrics: dict[str, Any] = field(default_factory=dict)
    errors: list[str] = field(default_factory=list)

    def as_dict(self) -> dict[str, Any]:
        return {
            "ok": bool(self.ok),
            "checks": dict(self.checks),
            "metrics": self.metrics,
            "errors": list(self.errors),
        }


def _load_report(path: str | Path | None, state_path: str | Path | None) -> dict[str, Any] | None:
    if path is not None:
        return read_json_file(path)
    if state_path is not None:
        candidate = sidecar_path(state_path, ".report.json")
        if candidate.exists():
            return read_json_file(candidate)
    return None


def _mapping(state: EmbeddingState) -> dict[str, int]:
    return {word: index for index, word in enumerate(state.vocab)}


def _mapping_difference(left: EmbeddingState, right: EmbeddingState) -> tuple[int, list[str]]:
    left_map = _mapping(left)
    right_map = _mapping(right)
    tokens = set(left_map) | set(right_map)
    differences = [token for token in tokens if left_map.get(token) != right_map.get(token)]
    return len(differences), sorted(differences)[:50]


def _state_row_diff(left: EmbeddingState, right: EmbeddingState) -> float:
    common_tokens = set(left.vocab) & set(right.vocab)
    if not common_tokens:
        return 0.0
    left_map = _mapping(left)
    right_map = _mapping(right)
    maximum = 0.0
    for token in common_tokens:
        left_row = left.embeddings[left_map[token]].astype(np.float64)
        right_row = right.embeddings[right_map[token]].astype(np.float64)
        if left_row.shape != right_row.shape:
            return float("inf")
        maximum = max(maximum, float(np.max(np.abs(left_row - right_row))))
    return maximum


def _archive_alignment(
    state: EmbeddingState,
    archive_path: str | Path | None,
    old_vocab_path: str | Path | None = None,
) -> tuple[dict[str, Any], list[str]]:
    errors: list[str] = []
    metrics: dict[str, Any] = {}
    old_size = int(state.old_vocab_size)
    old_rows = state.embeddings[:old_size]
    finite_count = int(np.size(old_rows) - np.count_nonzero(np.isfinite(old_rows)))
    metrics["old_rows_nonfinite"] = finite_count
    if finite_count:
        errors.append("old embedding rows contain non-finite values")
    metrics["old_vocab_size"] = old_size
    metrics["old_rows_shape"] = list(old_rows.shape)
    if archive_path is not None:
        archive_vocab, archive_rows, _ = load_archive(archive_path, old_vocab_path)
        metrics["archive_vocab_size"] = len(archive_vocab)
        metrics["old_vocab_prefix_equal"] = state.vocab[: len(archive_vocab)] == archive_vocab
        if not metrics["old_vocab_prefix_equal"]:
            errors.append("old vocabulary prefix differs from the archive")
        if archive_rows.shape[1] != old_rows.shape[1] or archive_rows.shape[0] != old_rows.shape[0]:
            errors.append("archive and state old row shapes differ")
            metrics["old_rows_archive_max_abs_diff"] = float("inf")
        else:
            difference = float(
                np.max(np.abs(old_rows.astype(np.float64) - archive_rows.astype(np.float64)))
            ) if old_rows.size else 0.0
            metrics["old_rows_archive_max_abs_diff"] = difference
            if difference > 3e-4:
                errors.append("old rows differ from the fixed-vocabulary archive by more than 3e-4")
            metrics["old_rows_frozen_max_abs_diff"] = difference
            if difference > 1e-6:
                errors.append("old rows moved by more than 1e-6 relative to the archive")
    return metrics, errors


def verify_state(
    state_path: str | Path,
    *,
    archive_path: str | Path | None = None,
    report_path: str | Path | None = None,
    state_b_path: str | Path | None = None,
    old_vocab_path: str | Path | None = None,
    old_row_tolerance: float = 1e-6,
    archive_tolerance: float = 3e-4,
    parity_tolerance: float = 1e-5,
) -> VerificationResult:
    checks: dict[str, bool] = {}
    metrics: dict[str, Any] = {}
    errors: list[str] = []
    state = load_state(state_path)
    checks["state_loaded"] = True
    checks["old_rows_finite"] = bool(np.all(np.isfinite(state.embeddings[: state.old_vocab_size])))
    if not checks["old_rows_finite"]:
        errors.append("old embedding rows contain NaN or infinity")
    checks["all_rows_finite"] = bool(np.all(np.isfinite(state.embeddings)))
    if not checks["all_rows_finite"]:
        errors.append("embedding state contains NaN or infinity")
    checks["vocab_unique"] = len(set(state.vocab)) == len(state.vocab)
    if not checks["vocab_unique"]:
        errors.append("vocabulary contains duplicate words")
    checks["old_vocab_size_valid"] = 0 <= state.old_vocab_size <= len(state.vocab)
    if not checks["old_vocab_size_valid"]:
        errors.append("old_vocab_size is outside the vocabulary")
    metrics["vocab_size"] = len(state.vocab)
    metrics["old_vocab_size"] = state.old_vocab_size
    metrics["new_vocab_size"] = state.new_vocab_size
    metrics["embedding_shape"] = list(state.embeddings.shape)
    metrics["history_samples"] = len(state.history)

    if archive_path is not None:
        archive_metrics, archive_errors = _archive_alignment(state, archive_path, old_vocab_path)
        metrics.update(archive_metrics)
        errors.extend(archive_errors)
        difference = float(metrics.get("old_rows_archive_max_abs_diff", float("inf")))
        checks["old_rows_match_archive_1e_6"] = difference <= old_row_tolerance
        checks["old_rows_match_archive_3e_4"] = difference <= archive_tolerance

    report = _load_report(report_path, state_path)
    if report is not None:
        checks["report_ok"] = bool(report.get("ok", False))
        if not checks["report_ok"]:
            errors.append("report is not marked ok")
        decisions = report.get("decisions", [])
        summary = report.get("summary", {})
        raw_samples = int(summary.get("raw_samples", len(decisions)))
        indices = [int(item.get("index", -1)) for item in decisions]
        checks["decision_count_matches"] = len(decisions) == raw_samples
        checks["decision_indices_cover_corpus"] = sorted(indices) == list(range(raw_samples))
        if not checks["decision_count_matches"]:
            errors.append("decision rows do not cover raw_samples")
        if not checks["decision_indices_cover_corpus"]:
            errors.append("decision indices are not a permutation of 0..raw_samples-1")
        decision_counts = {"TRAINED": 0, "MERGED": 0, "MISSING_SEQUENCE": 0}
        for item in decisions:
            decision_counts[item.get("decision", "")] = decision_counts.get(item.get("decision", ""), 0) + 1
        summary_names = {
            "TRAINED": "trained_samples",
            "MERGED": "merged_samples",
            "MISSING_SEQUENCE": "missing_sequence_samples",
        }
        expected_sum = (
            int(summary.get("trained_samples", 0))
            + int(summary.get("merged_samples", 0))
            + int(summary.get("missing_sequence_samples", 0))
        )
        checks["summary_decision_sum"] = expected_sum == raw_samples
        checks["decision_counts_consistent"] = all(
            int(summary.get(summary_names[key], 0)) == value
            for key, value in decision_counts.items()
        )
        if not checks["summary_decision_sum"]:
            errors.append("trained+merged+missing counts do not equal raw samples")
        if not checks["decision_counts_consistent"]:
            errors.append("report decision_counts disagree with per-sample decisions")
        checks["report_vocab_size_consistent"] = (
            int(summary.get("final_vocab_size", -1)) == len(state.vocab)
            and int(summary.get("old_vocab_size", -1)) == state.old_vocab_size
            and int(summary.get("new_vocab_size", -1)) == state.new_vocab_size
        )
        if not checks["report_vocab_size_consistent"]:
            errors.append("report vocabulary counts disagree with the state")
        updates = report.get("updates", {})
        cumulative = updates.get("new_word_cumulative_update_counts", {})
        cumulative_samples = updates.get("new_word_cumulative_sample_counts", {})
        count_match = True
        sample_match = True
        mapping = _mapping(state)
        for word, value in cumulative.items():
            index = mapping.get(word)
            if index is None or int(state.token_counts[index]) != int(value):
                count_match = False
                break
        for word, value in cumulative_samples.items():
            index = mapping.get(word)
            if index is None or int(state.token_sample_counts[index]) != int(value):
                sample_match = False
                break
        checks["update_counts_match_state"] = count_match
        checks["update_sample_counts_match_state"] = sample_match
        if not count_match:
            errors.append("per-word update counts disagree with state sufficient statistics")
        if not sample_match:
            errors.append("per-word sample counts disagree with state sufficient statistics")
        audit = report.get("audit", {})
        checks["decision_coverage_ok"] = bool(audit.get("decision_coverage_ok", checks.get("decision_indices_cover_corpus", False)))
        checks["old_rows_not_reinitialized"] = int(audit.get("old_rows_written_as_new_init", 0)) == 0
        checks["duplicate_word_updates_zero"] = (
            int(audit.get("duplicate_samples_counted_in_word_frequency", 0)) == 0
            and int(summary.get("duplicate_samples_counted_in_word_frequency", 0)) == 0
        )
        checks["contamination_zero"] = int(audit.get("new_rows_from_samples_without_word", 0)) == 0
        for key in (
            "old_rows_written_as_new_init",
            "duplicate_samples_counted_in_word_frequency",
            "new_rows_from_samples_without_word",
            "old_row_changes_from_empty_description",
            "old_row_changes_from_new_word_only_description",
            "old_row_changes_from_missing_sequence",
        ):
            if int(audit.get(key, 0)) != 0:
                errors.append(f"audit field {key} is not zero")
        metrics["report_raw_samples"] = raw_samples
        metrics["report_decision_counts"] = decision_counts

    if state_b_path is not None:
        state_b = load_state(state_b_path)
        mapping_difference, examples = _mapping_difference(state, state_b)
        row_difference = _state_row_diff(state, state_b)
        metrics["parity_mapping_difference_count"] = mapping_difference
        metrics["parity_mapping_difference_examples"] = examples
        metrics["parity_embedding_max_abs_diff"] = row_difference
        checks["parity_mapping_identical"] = mapping_difference == 0
        checks["parity_embeddings_1e_5"] = row_difference <= parity_tolerance
        if mapping_difference:
            errors.append("two-stage and one-shot vocabulary mappings differ")
        if row_difference > parity_tolerance:
            errors.append("two-stage and one-shot embeddings differ by more than 1e-5")
        if archive_path is not None:
            archive_metrics_b, archive_errors_b = _archive_alignment(state_b, archive_path, old_vocab_path)
            metrics["parity_old_rows_archive_max_abs_diff"] = archive_metrics_b.get(
                "old_rows_archive_max_abs_diff"
            )
            checks["parity_old_rows_match_archive"] = (
                archive_metrics_b.get("old_rows_archive_max_abs_diff", float("inf")) <= old_row_tolerance
            )
            if archive_errors_b:
                errors.extend(f"parity: {item}" for item in archive_errors_b)

    checks["archive_alignment"] = (
        metrics.get("old_rows_archive_max_abs_diff", 0.0) <= archive_tolerance
        if archive_path is not None
        else True
    )
    checks["no_errors"] = not errors
    ok = all(checks.values())
    return VerificationResult(ok=ok, checks=checks, metrics=metrics, errors=errors)
