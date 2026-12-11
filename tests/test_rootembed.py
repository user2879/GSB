from __future__ import annotations

import hashlib
import json
from pathlib import Path

import numpy as np
import pytest

from rootembed.engine import BatchOptions, run_batch
from rootembed.cli import main as cli_main
from rootembed.errors import E_BATCH_TOO_LARGE, RootEmbedError
from rootembed.generate import generate_sample_set, write_archive
from rootembed.io import load_state
from rootembed.schema import CorpusIterator
from rootembed.tokenizer import Tokenizer
from rootembed.verify import verify_state


@pytest.fixture(scope="module")
def sample_assets(tmp_path_factory):
    root = tmp_path_factory.mktemp("sample")
    assets = generate_sample_set(root)
    return Path(root), assets


def _run(sample_root: Path, assets, out_name: str, **kwargs):
    out = sample_root / "artifacts" / f"{out_name}.npz"
    report = sample_root / "artifacts" / f"{out_name}.report.json"
    result = run_batch(
        BatchOptions(
            corpus=str(sample_root / "data/sample/corpus_all.jsonl"),
            config=str(sample_root / "model/model_config.json"),
            old_embeddings=str(sample_root / "model/old_embeddings.npz"),
            vocab=str(sample_root / "data/sample/vocab_final.json"),
            word_counts=str(sample_root / "data/sample/word_counts.json"),
            out=str(out),
            report=str(report),
            **kwargs,
        )
    )
    return result, out, report


def _deduped_counts(corpus_path: Path, vocab: list[str]) -> tuple[dict[str, int], dict[str, int], int]:
    tokenizer = Tokenizer(vocab, mode="auto")
    seen: set[str] = set()
    occurrences = {word: 0 for word in vocab}
    samples = {word: 0 for word in vocab}
    unique = 0
    for record in CorpusIterator(corpus_path):
        if record.key in seen:
            continue
        seen.add(record.key)
        unique += 1
        present = set()
        for token in tokenizer.tokenize(record.description, record.description_tokens):
            if token in occurrences:
                occurrences[token] += 1
                present.add(token)
        for token in present:
            samples[token] += 1
    return occurrences, samples, unique


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def test_old_rows_are_frozen_and_archive_aligned(sample_assets):
    root, assets = sample_assets
    result, out, report = _run(root, assets, "frozen")
    state = load_state(out)
    archive = np.load(root / "model/old_embeddings.npz", allow_pickle=False)
    old = state.embeddings[: state.old_vocab_size].astype(np.float64)
    archived = archive["embeddings"].astype(np.float64)
    assert np.max(np.abs(old - archived)) <= 1e-6
    assert np.max(np.abs(old - archived)) <= 3e-4
    assert np.all(np.isfinite(old))
    assert result.report["audit"]["old_rows_written_as_new_init"] == 0
    assert result.report["audit"]["old_rows_max_abs_diff"] == 0.0
    assert result.report["audit"]["old_rows_archive_max_abs_diff"] == 0.0
    assert result.report["audit"]["old_rows_nonfinite"] == 0
    summary = result.report["summary"]
    assert summary["trained_samples"] + summary["merged_samples"] + summary["missing_sequence_samples"] == summary["raw_samples"]


def test_new_word_attribution_matches_independent_counts(sample_assets):
    root, assets = sample_assets
    result, out, report = _run(root, assets, "attribution")
    state = load_state(out)
    expected_occurrences, expected_samples, unique = _deduped_counts(
        root / "data/sample/corpus_all.jsonl", state.vocab
    )
    mapping = {word: index for index, word in enumerate(state.vocab)}
    for word in state.vocab[state.old_vocab_size :]:
        index = mapping[word]
        assert int(state.token_counts[index]) == expected_occurrences[word]
        assert int(state.token_sample_counts[index]) == expected_samples[word]
    assert unique == result.report["summary"]["unique_samples"]
    assert result.report["updates"]["new_word_update_counts"] == {
        word: expected_occurrences[word] for word in state.vocab[state.old_vocab_size :]
    }
    assert result.report["audit"]["new_rows_from_samples_without_word"] == 0


def test_duplicate_submissions_merge_to_first_and_do_not_inflate_counts(sample_assets):
    root, assets = sample_assets
    result, _, _ = _run(root, assets, "duplicates")
    merged = [item for item in result.report["decisions"] if item["decision"] == "MERGED"]
    assert len(merged) == 4
    for item in merged:
        target = item["duplicate_of"]
        assert target["sample_id"]
        assert target["plant_id"] == item["plant_id"]
        assert target["observation_batch"] == item["observation_batch"]
        assert item["contributes_to_word_frequency"] is False
    assert result.report["summary"]["merged_samples"] == len(merged)
    assert result.report["audit"]["duplicate_samples_counted_in_word_frequency"] == 0


def test_empty_and_new_word_only_descriptions_leave_old_rows_untouched(sample_assets):
    root, assets = sample_assets
    result, out, _ = _run(root, assets, "empty")
    state = load_state(out)
    archive = np.load(root / "model/old_embeddings.npz", allow_pickle=False)["embeddings"]
    assert np.array_equal(state.embeddings[: state.old_vocab_size], archive)
    summary = result.report["summary"]
    assert summary["empty_description_samples"] >= 1
    assert summary["new_word_only_description_samples"] >= 1
    for key in (
        "old_row_changes_from_empty_description",
        "old_row_changes_from_new_word_only_description",
        "old_row_changes_from_missing_sequence",
    ):
        assert result.report["audit"][key] == 0


def test_missing_sequence_distinguishes_description_participation(sample_assets):
    root, assets = sample_assets
    result, _, _ = _run(root, assets, "missing")
    missing = [item for item in result.report["decisions"] if item["decision"] == "MISSING_SEQUENCE"]
    assert len(missing) == 3
    assert any(item["description_in_word_frequency"] for item in missing)
    assert any(not item["description_in_word_frequency"] for item in missing)
    summary = result.report["summary"]
    assert summary["missing_sequence_description_counted"] + summary["missing_sequence_description_skipped"] == len(missing)
    assert result.report["audit"]["missing_sequence_nan_count"] == 0


def test_decision_rows_cover_corpus_without_overlap(sample_assets):
    root, assets = sample_assets
    result, _, report = _run(root, assets, "coverage")
    decisions = result.report["decisions"]
    indices = sorted(item["index"] for item in decisions)
    assert indices == list(range(result.report["summary"]["raw_samples"]))
    assert len({item["index"] for item in decisions}) == len(decisions)
    assert set(item["decision"] for item in decisions) <= {"TRAINED", "MERGED", "MISSING_SEQUENCE"}


def test_two_stage_and_one_shot_are_identical(sample_assets):
    root, assets = sample_assets
    out_dir = root / "artifacts/parity"
    run_batch(
        BatchOptions(
            corpus=str(root / "data/sample/corpus_all.jsonl"),
            config=str(root / "model/model_config.json"),
            old_embeddings=str(root / "model/old_embeddings.npz"),
            vocab=str(root / "data/sample/vocab_final.json"),
            word_counts=str(root / "data/sample/word_counts.json"),
            out=str(out_dir / "one.npz"),
        )
    )
    stage_a = run_batch(
        BatchOptions(
            corpus=str(root / "data/sample/corpus_a.jsonl"),
            config=str(root / "model/model_config.json"),
            old_embeddings=str(root / "model/old_embeddings.npz"),
            vocab=str(root / "data/sample/vocab_after_stage_a.json"),
            out=str(out_dir / "stage_a.npz"),
        )
    )
    stage_b = run_batch(
        BatchOptions(
            corpus=str(root / "data/sample/corpus_b.jsonl"),
            config=str(root / "model/model_config.json"),
            old_embeddings=str(root / "model/old_embeddings.npz"),
            vocab=str(root / "data/sample/vocab_final.json"),
            state_in=str(out_dir / "stage_a.npz"),
            out=str(out_dir / "stage_b.npz"),
        )
    )
    verification = verify_state(
        out_dir / "one.npz",
        archive_path=root / "model/old_embeddings.npz",
        report_path=out_dir / "one.report.json",
        state_b_path=out_dir / "stage_b.npz",
    )
    assert verification.ok, verification.errors
    assert verification.metrics["parity_mapping_difference_count"] == 0
    assert verification.metrics["parity_embedding_max_abs_diff"] <= 1e-5
    assert stage_a.report["summary"]["final_vocab_size"] <= 2000 + stage_b.report["summary"]["old_vocab_size"] + 2000


def test_batch_rejects_too_many_samples_without_touching_previous_state(sample_assets, tmp_path):
    root, assets = sample_assets
    result, out, report = _run(root, assets, "preserve")
    before = _sha256(out)
    corpus = tmp_path / "too_many.jsonl"
    with open(corpus, "w", encoding="utf-8") as handle:
        for index in range(12001):
            handle.write(json.dumps({
                "sample_id": f"S{index}",
                "plant_id": f"P{index}",
                "observation_batch": "B",
                "growth": [1, 2, 3],
                "description": "old_0000 newa_0000",
            }) + "\n")
    with pytest.raises(RootEmbedError) as error:
        run_batch(
            BatchOptions(
                corpus=str(corpus),
                config=str(root / "model/model_config.json"),
                old_embeddings=str(root / "model/old_embeddings.npz"),
                vocab=str(root / "data/sample/vocab_final.json"),
                out=str(out),
                report=str(report),
            )
        )
    assert error.value.code == E_BATCH_TOO_LARGE
    assert _sha256(out) == before


def test_batch_rejects_too_many_new_words_without_writing(sample_assets, tmp_path):
    root, assets = sample_assets
    old_vocab = json.loads((root / "model/vocab_old.json").read_text(encoding="utf-8"))
    vocab = tmp_path / "too_many_words.json"
    vocab.write_text(json.dumps(old_vocab + [f"extra_{index}" for index in range(2001)]), encoding="utf-8")
    corpus = tmp_path / "one.jsonl"
    corpus.write_text(json.dumps({
        "sample_id": "S0",
        "plant_id": "P0",
        "observation_batch": "B",
        "growth": [1, 2, 3],
        "description": "old_0000",
    }) + "\n", encoding="utf-8")
    out = tmp_path / "should_not_exist.npz"
    with pytest.raises(RootEmbedError) as error:
        run_batch(
            BatchOptions(
                corpus=str(corpus),
                config=str(root / "model/model_config.json"),
                old_embeddings=str(root / "model/old_embeddings.npz"),
                vocab=str(vocab),
                out=str(out),
            )
        )
    assert error.value.code == E_BATCH_TOO_LARGE
    assert not out.exists()


def test_repeated_word_in_description_updates_once_per_occurrence(tmp_path):
    old_vocab = ["old_a", "old_b"]
    new_vocab = ["new_repeat", "new_duplicate_only"]
    config = {
        "embedding_dim": 8,
        "hidden_dim": 12,
        "seed": 7,
        "tokenizer": {"mode": "whitespace"},
    }
    config_path = tmp_path / "config.json"
    config_path.write_text(json.dumps(config), encoding="utf-8")
    archive = write_archive(tmp_path / "archive.npz", old_vocab, 8, seed=7, config=config)
    vocab_path = tmp_path / "vocab.json"
    vocab_path.write_text(json.dumps(old_vocab + new_vocab), encoding="utf-8")
    corpus = tmp_path / "corpus.jsonl"
    rows = [
        {"sample_id": "A", "plant_id": "P1", "observation_batch": "B1", "growth": [1, 2, 3], "description": "old_a new_repeat new_repeat"},
        {"sample_id": "B", "plant_id": "P1", "observation_batch": "B1", "growth": [9, 9, 9], "description": "new_repeat new_duplicate_only"},
        {"sample_id": "C", "plant_id": "P2", "observation_batch": "B1", "growth": [], "description": "new_repeat old_b"},
        {"sample_id": "D", "plant_id": "P3", "observation_batch": "B1", "growth": [2, 3, 4], "description": ""},
    ]
    corpus.write_text("\n".join(json.dumps(row) for row in rows) + "\n", encoding="utf-8")
    result = run_batch(
        BatchOptions(
            corpus=str(corpus),
            config=str(config_path),
            old_embeddings=str(archive),
            vocab=str(vocab_path),
            out=str(tmp_path / "state.npz"),
        )
    )
    assert result.report["updates"]["new_word_update_counts"]["new_repeat"] == 3
    assert result.report["updates"]["new_word_sample_counts"]["new_repeat"] == 2
    assert result.report["updates"]["new_word_update_counts"]["new_duplicate_only"] == 0
    decisions = result.report["decisions"]
    assert decisions[1]["decision"] == "MERGED"
    assert decisions[1]["duplicate_of"]["sample_id"] == "A"
    assert result.report["summary"]["merged_samples"] == 1


def test_verify_command_checks_state_report_and_archive(sample_assets):
    root, assets = sample_assets
    result, out, report = _run(root, assets, "verify")
    verification = verify_state(out, archive_path=root / "model/old_embeddings.npz", report_path=report)
    assert verification.ok, verification.errors
    assert verification.checks["old_rows_match_archive_1e_6"]
    assert verification.checks["old_rows_match_archive_3e_4"]
    assert verification.checks["decision_coverage_ok"]
    assert verification.metrics["old_rows_nonfinite"] == 0


def test_npy_archive_with_separate_old_and_new_vocab(tmp_path):
    old_vocab = ["old_a", "old_b", "old_c"]
    new_vocab = ["fresh_x", "fresh_y"]
    config = {"embedding_dim": 6, "hidden_dim": 8, "seed": 17, "tokenizer": {"mode": "whitespace"}}
    config_path = tmp_path / "config.json"
    config_path.write_text(json.dumps(config), encoding="utf-8")
    old_matrix = np.arange(18, dtype=np.float32).reshape(3, 6) / 10.0
    np.save(tmp_path / "old_rows.npy", old_matrix)
    old_vocab_path = tmp_path / "old_vocab.json"
    old_vocab_path.write_text(json.dumps(old_vocab), encoding="utf-8")
    new_vocab_path = tmp_path / "new_vocab.json"
    new_vocab_path.write_text(json.dumps(new_vocab), encoding="utf-8")
    corpus = tmp_path / "corpus.jsonl"
    corpus.write_text(json.dumps({
        "sample_id": "S0",
        "plant_id": "P0",
        "observation_batch": "B0",
        "growth": [1, 2, 3],
        "description": "old_a fresh_x fresh_y",
    }) + "\n", encoding="utf-8")
    out = tmp_path / "state.npz"
    result = run_batch(
        BatchOptions(
            corpus=str(corpus),
            config=str(config_path),
            old_embeddings=str(tmp_path / "old_rows.npy"),
            old_vocab=str(old_vocab_path),
            vocab=str(new_vocab_path),
            vocab_mode="new",
            out=str(out),
        )
    )
    state = load_state(out)
    assert state.vocab == old_vocab + new_vocab
    assert np.array_equal(state.embeddings[:3], old_matrix)
    assert result.report["summary"]["new_words_this_batch"] == 2
    assert result.report["updates"]["new_word_update_counts"]["fresh_x"] == 1


def test_late_added_word_replays_prior_history_identically(tmp_path):
    old_vocab = ["old"]
    final_new = ["early", "late"]
    config = {"embedding_dim": 8, "hidden_dim": 10, "seed": 31, "tokenizer": {"mode": "whitespace"}}
    config_path = tmp_path / "config.json"
    config_path.write_text(json.dumps(config), encoding="utf-8")
    archive = write_archive(tmp_path / "archive.npz", old_vocab, 8, seed=31, config=config)
    vocab_early = tmp_path / "vocab_early.json"
    vocab_early.write_text(json.dumps(old_vocab + ["early"]), encoding="utf-8")
    vocab_final = tmp_path / "vocab_final.json"
    vocab_final.write_text(json.dumps(old_vocab + final_new), encoding="utf-8")
    corpus_a = tmp_path / "a.jsonl"
    corpus_a.write_text(json.dumps({
        "sample_id": "A0", "plant_id": "P1", "observation_batch": "B1",
        "growth": [1, 2, 3], "description": "old early late",
    }) + "\n", encoding="utf-8")
    corpus_b = tmp_path / "b.jsonl"
    corpus_b.write_text(json.dumps({
        "sample_id": "B0", "plant_id": "P2", "observation_batch": "B1",
        "growth": [4, 5, 6], "description": "old late early",
    }) + "\n", encoding="utf-8")
    corpus_all = tmp_path / "all.jsonl"
    corpus_all.write_text(corpus_a.read_text(encoding="utf-8") + corpus_b.read_text(encoding="utf-8"), encoding="utf-8")
    run_batch(BatchOptions(
        corpus=str(corpus_all), config=str(config_path), old_embeddings=str(archive),
        vocab=str(vocab_final), out=str(tmp_path / "one.npz"),
    ))
    run_batch(BatchOptions(
        corpus=str(corpus_a), config=str(config_path), old_embeddings=str(archive),
        vocab=str(vocab_early), out=str(tmp_path / "stage_a.npz"),
    ))
    run_batch(BatchOptions(
        corpus=str(corpus_b), config=str(config_path), old_embeddings=str(archive),
        vocab=str(vocab_final), state_in=str(tmp_path / "stage_a.npz"),
        out=str(tmp_path / "stage_b.npz"),
    ))
    verification = verify_state(
        tmp_path / "one.npz", archive_path=archive,
        report_path=tmp_path / "one.report.json",
        state_b_path=tmp_path / "stage_b.npz",
    )
    assert verification.ok, verification.errors
    assert verification.metrics["parity_embedding_max_abs_diff"] <= 1e-5
    assert verification.metrics["parity_mapping_difference_count"] == 0


def test_cli_all_smoke(tmp_path, capsys):
    code = cli_main(["all", "--root", str(tmp_path), "--out", str(tmp_path / "parity")])
    captured = capsys.readouterr()
    assert code == 0
    assert '"ok": true' in captured.out
