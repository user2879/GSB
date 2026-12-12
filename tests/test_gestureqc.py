from __future__ import annotations

import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import numpy as np

from gestureqc.generate import _benchmark_lengths, sample_records, write_sample_corpus
from gestureqc.model import FixedGestureModel, load_config, weights_digest, write_model_config
from gestureqc.pipeline import (
    build_review_list,
    build_session_outputs,
    compare_batching,
    compare_precision,
    compare_to_reference,
    load_reference,
    run_inference,
    run_review,
    write_reference,
)
from gestureqc.schema import load_records, parse_record


class GestureQCTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.temp = tempfile.TemporaryDirectory()
        cls.root = Path(cls.temp.name)
        cls.config = write_model_config(cls.root / "model", seed=777)
        cls.model = FixedGestureModel.from_config(cls.config)
        cls.sample = write_sample_corpus(cls.root / "sample", seed=991)
        cls.records = load_records(cls.sample["path"])
        cls.reference_path = cls.root / "reference.jsonl"
        write_reference(cls.records, cls.model, cls.reference_path)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.temp.cleanup()

    def _results(self, precision: str, batch_size: int, seed: int | None = None):
        run = run_inference(
            self.records,
            self.model,
            precision=precision,
            batch_size=batch_size,
            max_batch_frames=4096,
            shuffle_seed=seed,
        )
        return run, {row["record_key"]: row for row in run["results"]}

    def test_fixed_weights_are_verified_and_read_only(self) -> None:
        loaded = load_config(self.config.path)
        with np.load(loaded.weights_path, allow_pickle=False) as payload:
            arrays = {name: np.asarray(payload[name]) for name in payload.files}
        self.assertEqual(weights_digest(arrays), loaded.expected_weights_digest)
        for array in (self.model.w1, self.model.b1, self.model.w2, self.model.b2):
            self.assertFalse(array.flags.writeable)

    def test_edge_records_and_occurrence_counts(self) -> None:
        counts = {}
        for record in self.records:
            counts[record.clip_id] = counts.get(record.clip_id, 0) + 1
        self.assertEqual(counts["DUP-SAME-SESSION"], 3)
        self.assertEqual(counts["CONFLICT-CROSS-SESSION"], 2)
        all_invalid = [record for record in self.records if record.undecidable_reason in {
            "all_frames_invalid", "valid_range_out_of_bounds", "empty_valid_range"
        }]
        single = [record for record in self.records if record.undecidable_reason == "single_valid_frame"]
        self.assertEqual(len(all_invalid), 2)
        self.assertEqual(len(single), 1)
        run, _ = self._results("full", 16)
        self.assertEqual(run["output_records"], len(self.records))
        self.assertEqual(run["identity_mismatches"], 0)

    def test_boundary_pair_depends_only_on_effective_range(self) -> None:
        selected = [record for record in self.records if record.clip_id.startswith("EDGE-BOUNDARY")]
        self.assertEqual(len(selected), 2)
        outputs = self.model.infer_batch(selected, precision="full")
        self.assertEqual(outputs[0]["class_name"], outputs[1]["class_name"])
        self.assertEqual(outputs[0]["confidence"], outputs[1]["confidence"])
        payload = copy.deepcopy(selected[0].raw)
        for index in list(range(int(payload["valid_start"]))) + list(range(int(payload["valid_end"]) + 1, len(payload["frames"]))):
            payload["frames"][index] = [[123456.0 + index, -654321.0 - index, 0.0] for _ in range(21)]
        altered = parse_record(payload, source_index=999, occurrence=0)
        single = self.model.infer_batch([selected[0]], precision="full")[0]
        changed = self.model.infer_batch([altered], precision="full")[0]
        self.assertEqual(single["class_name"], changed["class_name"])
        self.assertEqual(single["confidence"], changed["confidence"])

    def test_batch_size_and_shuffle_are_invariant(self) -> None:
        _, baseline = self._results("fp16", 8, 20261211)
        _, shuffled = self._results("fp16", 64, 20261212)
        self.assertEqual(set(baseline), set(shuffled))
        comparison = compare_batching(list(baseline.values()), list(shuffled.values()), self.config)
        self.assertTrue(comparison["pass"], comparison)
        self.assertEqual(comparison["class_mismatches"], 0)
        self.assertEqual(comparison["new_undecidable"], 0)
        self.assertEqual(comparison["session_class_count_absolute_difference"], 0)

    def test_half_precision_and_archive_alignment(self) -> None:
        full, _ = self._results("full", 8)
        half, _ = self._results("fp16", 64)
        precision = compare_precision(full["results"], half["results"], self.config)
        self.assertTrue(precision["pass"], precision)
        self.assertLessEqual(precision["class_mismatch_rate"], 0.01)
        self.assertLessEqual(precision["max_confidence_delta"], 0.02)
        reference = load_reference(self.reference_path, self.config)
        archive = compare_to_reference(full["results"], reference)
        self.assertTrue(archive["pass"], archive)
        self.assertEqual(archive["agreement_rate"], 1.0)
        self.assertEqual(archive["missing_reference"], 0)

    def test_session_mapping_and_review_count_closure(self) -> None:
        full, _ = self._results("full", 16)
        session_output = build_session_outputs(full["results"], self.config)
        conflict = session_output["clip_to_session"]["CONFLICT-CROSS-SESSION"]
        self.assertTrue(conflict["conflict"])
        self.assertIsNone(conflict["session_id"])
        duplicate = session_output["clip_to_session"]["DUP-SAME-SESSION"]
        self.assertEqual(duplicate["occurrence_count"], 3)
        self.assertFalse(duplicate["conflict"])
        conflict_sessions = [
            session
            for session in session_output["sessions"]
            if "CONFLICT-CROSS-SESSION" in session["conflicting_clip_ids"]
        ]
        self.assertGreaterEqual(len(conflict_sessions), 2)
        self.assertEqual(
            sum(session["conflicting_occurrence_count"] for session in conflict_sessions),
            conflict["occurrence_count"],
        )
        for session in session_output["sessions"]:
            self.assertEqual(sum(session["class_counts"].values()), session["valid_clip_count"])
            self.assertEqual(
                session["valid_clip_count"] + session["undecidable_clip_count"],
                session["total_occurrences"],
            )
        review = build_review_list(full["results"], self.config, precision_comparison=None)
        self.assertTrue(review["count_matches"])
        self.assertEqual(review["total"], sum(review["counts"].values()))
        self.assertEqual(review["counts"]["all_invalid"], 2)
        self.assertEqual(review["counts"]["single_valid_frame"], 1)

    def test_unstable_review_reports_class_and_delta(self) -> None:
        full, _ = self._results("full", 16)
        item = {
            "record_key": full["results"][0]["record_key"],
            "full_class": "hello",
            "fp16_class": "please",
            "class_changed": True,
            "confidence_delta": 0.004,
            "magnitude": 0.004,
        }
        review = build_review_list(
            full["results"],
            self.config,
            precision_comparison={"unstable_items": [item]},
        )
        unstable = [row for row in review["items"] if row["reason"] == "fp16_unstable"]
        self.assertEqual(len(unstable), 1)
        self.assertEqual(unstable[0]["class_difference"]["full"], "hello")
        self.assertEqual(unstable[0]["class_difference"]["fp16"], "please")
        self.assertAlmostEqual(unstable[0]["confidence_delta"], 0.004)

    def test_fp16_run_uses_archive_differences_for_review(self) -> None:
        report = run_review(
            self.records,
            self.model,
            precision="fp16",
            batch_size=8,
            max_batch_frames=4096,
            reference_path=self.reference_path,
        )
        self.assertEqual(report["review"]["total"], sum(report["review"]["counts"].values()))
        self.assertIn("unstable_items", report["comparison_to_full_precision_archive"])

    def test_exclusive_range_and_alias_parsing(self) -> None:
        frames = [[[float(j), float(j + 1), 1.0] for j in range(21)] for _ in range(12)]
        payload = {
            "fragment_id": "ALIAS",
            "recording_session": "S-A",
            "keypoints": frames,
            "valid_frame_start": 2,
            "valid_end_exclusive": 8,
        }
        record = parse_record(payload, source_index=0, occurrence=0)
        self.assertEqual(record.clip_id, "ALIAS")
        self.assertEqual(record.session_id, "S-A")
        self.assertEqual(record.valid_frame_count, 6)
        self.assertTrue(record.is_decidable)

    def test_benchmark_lengths_preserve_average_and_ratio(self) -> None:
        lengths = _benchmark_lengths(6000, 120, mixed=True)
        self.assertEqual(len(lengths), 6000)
        self.assertEqual(int(lengths.sum()), 6000 * 120)
        self.assertEqual(int(lengths.min()), 40)
        self.assertEqual(int(lengths.max()), 1200)
        self.assertGreaterEqual(lengths.max() / lengths.min(), 20.0)

    def test_cli_all_end_to_end(self) -> None:
        output = self.root / "cli-all"
        completed = subprocess.run(
            [
                sys.executable,
                "-m",
                "gestureqc",
                "all",
                "--root",
                str(output),
                "--batch-size-min",
                "4",
                "--batch-size-max",
                "16",
                "--max-batch-frames",
                "4096",
                "--seed",
                "445",
            ],
            text=True,
            capture_output=True,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr or completed.stdout)
        summary = json.loads((output / "artifacts" / "sample" / "summary.json").read_text(encoding="utf-8"))
        self.assertTrue(summary["pass"])
        self.assertEqual(summary["comparison_to_full_precision_archive"]["agreement_rate"], 1.0)


if __name__ == "__main__":
    unittest.main()
