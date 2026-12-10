from __future__ import annotations

import json
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest

import numpy as np

from bindingqc.generate import (
    _mixed_lengths,
    generate_leaf_payloads,
    sample_records,
)
from bindingqc.model import (
    MultiTaskBindingModel,
    build_weights,
    load_config,
    weights_digest,
    write_model_config,
)
from bindingqc.pipeline import (
    compare_results_to_reference,
    gradient_norm,
    resource_pass,
    run_records,
)
from bindingqc.schema import (
    CorpusError,
    LeafRecord,
    dedupe_records,
    iter_records,
    parse_record,
)


class BindingqcAcceptanceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.temp = tempfile.TemporaryDirectory()
        cls.root = Path(cls.temp.name)
        cls.model_dir = cls.root / "model"
        cls.config = write_model_config(cls.model_dir, seed=777)
        cls.model = MultiTaskBindingModel.from_config(cls.config)
        cls.payloads = sample_records(cls.model, seed=991)
        cls.records = [
            parse_record(payload, source_index=index)
            for index, payload in enumerate(cls.payloads)
        ]
        cls.unique, cls.dedupe_audit = dedupe_records(cls.records)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.temp.cleanup()

    def _reference_map(self, records=None):
        records = self.unique if records is None else records
        return {
            row["record_key"]: row
            for row in self.model.infer_many_reference(records)
        }

    def _assert_matches_reference(self, results, reference):
        self.assertEqual({row["record_key"] for row in results}, set(reference))
        for row in results:
            expected = reference[row["record_key"]]
            self.assertEqual(row["record_id"], expected["record_id"])
            self.assertEqual(row["batch_id"], expected["batch_id"])
            self.assertEqual(row["disposition"], expected["disposition"])
            self.assertEqual(
                row["triggered_class_indices"], expected["triggered_class_indices"]
            )
            self.assertEqual(len(row["probabilities"]), len(expected["probabilities"]))
            for actual, wanted in zip(row["probabilities"], expected["probabilities"]):
                self.assertLessEqual(abs(actual - wanted), 1e-4)
            self.assertEqual(row["invalid_positions_counted"], 0)
            self.assertEqual(row["valid_steps"], expected["valid_steps"])

    def test_fixed_weights_and_readonly(self) -> None:
        loaded = load_config(self.config.path)
        self.assertTrue(loaded.weights_path.exists())
        with np.load(loaded.weights_path, allow_pickle=False) as payload:
            arrays = {name: np.asarray(payload[name]) for name in payload.files}
        self.assertEqual(weights_digest(arrays), loaded.expected_weights_digest)
        generated = build_weights(
            loaded.seed, loaded.feature_dim, loaded.hidden_dim, loaded.num_classes
        )
        self.assertEqual(weights_digest(generated), loaded.expected_weights_digest)
        for array in (self.model.w1, self.model.b1, self.model.w2, self.model.b2):
            self.assertFalse(array.flags.writeable)
        self.assertTrue(8 <= loaded.num_classes <= 14)

    def test_batch_sizes_match_single_record_reference(self) -> None:
        reference = self._reference_map()
        for batch_size in (8, 13, 17, 32, 64):
            with self.subTest(batch_size=batch_size):
                summary = run_records(self.unique, self.model, batch_size=batch_size)
                self._assert_matches_reference(summary["results"], reference)
                self.assertEqual(len(summary["results"]), len(self.unique))

    def test_order_invariance(self) -> None:
        baseline = run_records(self.unique, self.model, batch_size=32)["results"]
        baseline_map = {row["record_key"]: row for row in baseline}
        shuffled = list(self.unique)
        random.Random(20261211).shuffle(shuffled)
        for batch_size in (8, 19, 64):
            with self.subTest(batch_size=batch_size):
                rerun = run_records(shuffled, self.model, batch_size=batch_size)["results"]
                self.assertEqual(len(rerun), len(baseline))
                for row in rerun:
                    expected = baseline_map[row["record_key"]]
                    self.assertEqual(row["disposition"], expected["disposition"])
                    self.assertEqual(
                        row["triggered_class_indices"],
                        expected["triggered_class_indices"],
                    )
                    for actual, wanted in zip(row["probabilities"], expected["probabilities"]):
                        self.assertLessEqual(abs(actual - wanted), 1e-4)

    def test_multi_label_classes_counted_independently(self) -> None:
        reference = self._reference_map()
        results = run_records(self.unique, self.model, batch_size=8)["results"]
        num_classes = self.config.num_classes
        counts = [0] * num_classes
        defect_leaves = 0
        for row in results:
            if row["disposition"] == "defect":
                defect_leaves += 1
                for index in row["triggered_class_indices"]:
                    counts[index] += 1
        triggered_instances = sum(
            len(row["triggered_class_indices"])
            for row in results
            if row["disposition"] == "defect"
        )
        self.assertEqual(sum(counts), triggered_instances)
        # Every class is represented in the edge corpus via single-label rows.
        self.assertTrue(all(count > 0 for count in counts))
        multi = [row for row in results if len(row["triggered_class_indices"]) >= 2]
        self.assertGreater(len(multi), 0)
        self._assert_matches_reference(results, reference)
        self.assertEqual(defect_leaves, sum(1 for r in reference.values() if r["disposition"] == "defect"))

    def test_duplicate_records_merge_without_count_increment(self) -> None:
        self.assertGreater(self.dedupe_audit["duplicate_rows_merged"], 0)
        self.assertEqual(len({r.record_id for r in self.unique}), len(self.unique))
        raw_count = len(self.records)
        self.assertEqual(
            raw_count,
            self.dedupe_audit["unique_leaves"] + self.dedupe_audit["duplicate_rows_merged"],
        )
        results = run_records(self.unique, self.model, batch_size=16)["results"]
        keys = [row["record_key"] for row in results]
        self.assertEqual(len(keys), len(set(keys)))
        # A duplicated raw payload yields identical decisions after merge.
        dup_payload = dict(self.payloads[0])
        dup_record = parse_record(dup_payload, source_index=999, occurrence=1)
        self.assertEqual(dup_record.record_id, self.records[0].record_id)

    def test_no_defect_and_abstain_are_separate_lists(self) -> None:
        results = run_records(self.unique, self.model, batch_size=16)["results"]
        no_defect = [r for r in results if r["disposition"] == "no_defect"]
        abstain = [r for r in results if r["disposition"] == "abstain"]
        self.assertGreater(len(no_defect), 0)
        self.assertGreater(len(abstain), 0)
        # Neither list contributes to any class count.
        for row in no_defect + abstain:
            self.assertEqual(row["triggered_class_indices"], [])
        # Abstain covers both insufficient steps and low-confidence leaves.
        reasons = {row["decision_reason"] for row in abstain}
        self.assertIn("insufficient_valid_steps", reasons)
        self.assertIn("all_class_probabilities_below_abstain_threshold", reasons)
        # Empty / single-step records always abstain.
        for row in results:
            if row["valid_steps"] < self.config.min_valid_steps:
                self.assertEqual(row["disposition"], "abstain")
        # Partition covers every unique leaf exactly once.
        defect = [r for r in results if r["disposition"] == "defect"]
        self.assertEqual(
            len(defect) + len(no_defect) + len(abstain), len(results)
        )

    def test_weight_scaling_invariance(self) -> None:
        baseline = run_records(self.unique, self.model, batch_size=32)["results"]
        baseline_map = {row["record_key"]: row for row in baseline}
        for factor in (0.5, 1.0, 2.0, 4.0):
            with self.subTest(factor=factor):
                scaled = self.model.scaled_copy(factor)
                rerun = run_records(self.unique, scaled, batch_size=32)["results"]
                self.assertEqual(len(rerun), len(baseline))
                for row in rerun:
                    expected = baseline_map[row["record_key"]]
                    self.assertEqual(row["disposition"], expected["disposition"])
                    self.assertEqual(
                        row["triggered_class_indices"],
                        expected["triggered_class_indices"],
                    )

    def test_gradient_norm_batch_invariant_and_sample_weight_invariant(self) -> None:
        norms = {
            bs: gradient_norm(self.unique, self.model, batch_size=bs)["gradient_norm"]
            for bs in (8, 32, 64)
        }
        baseline = norms[8]
        for value in norms.values():
            self.assertLessEqual(abs(value - baseline) / baseline, 1e-3)
        weighted = [
            LeafRecord(
                source_index=r.source_index,
                record_id=r.record_id,
                batch_id=r.batch_id,
                values=r.values,
                valid=r.valid,
                sample_weight=r.sample_weight * 3.0,
                occurrence=r.occurrence,
                key=r.key,
                raw=r.raw,
            )
            for r in self.unique
        ]
        rescaled_norm = gradient_norm(weighted, self.model, batch_size=32)["gradient_norm"]
        self.assertLessEqual(abs(rescaled_norm - baseline) / baseline, 1e-3)

    def test_batch_group_attribution(self) -> None:
        results = run_records(self.unique, self.model, batch_size=8)["results"]
        groups: dict[str, dict[str, int]] = {}
        for row in results:
            group = groups.setdefault(
                row["batch_id"],
                {"leaves": 0, "defect": 0, "no_defect": 0, "abstain": 0},
            )
            group["leaves"] += 1
            if row["disposition"] == "defect":
                group["defect"] += 1
            elif row["disposition"] == "no_defect":
                group["no_defect"] += 1
            else:
                group["abstain"] += 1
        # Every leaf is attributed to exactly its declared process batch.
        declared = {r.record_id: r.batch_id for r in self.unique}
        for row in results:
            self.assertEqual(row["batch_id"], declared[row["record_id"]])
        self.assertEqual(sum(g["leaves"] for g in groups.values()), len(results))

    def test_batch_assignment_conflict_is_reported(self) -> None:
        payload_a = {
            "record_id": "CONF-1",
            "batch_id": "GX01",
            "values": [1.0, 2.0, 3.0, 4.0],
            "mask": [True, True, True, True],
        }
        payload_b = dict(payload_a, batch_id="GX02")
        records = [
            parse_record(payload_a, source_index=0),
            parse_record(payload_b, source_index=1, occurrence=1),
        ]
        unique, audit = dedupe_records(records)
        self.assertEqual(len(unique), 1)
        self.assertEqual(audit["batch_assignment_conflict_count"], 1)
        self.assertEqual(unique[0].batch_id, "GX01")

    def test_mixed_lengths_cover_zero_to_twenty_thousand(self) -> None:
        lengths = _mixed_lengths(2000, 256)
        self.assertEqual(len(lengths), 2000)
        self.assertIn(0, lengths)
        self.assertIn(1, lengths)
        self.assertIn(20000, lengths)
        self.assertGreaterEqual(max(lengths), 20000)
        payloads = list(
            generate_leaf_payloads(
                self.model, leaves=400, average_length=128, mixed=True, seed=4242
            )
        )
        records = [parse_record(p, source_index=i) for i, p in enumerate(payloads)]
        unique, _ = dedupe_records(records)
        reference = self._reference_map(unique)
        for batch_size in (8, 32, 64):
            summary = run_records(unique, self.model, batch_size=batch_size)
            self._assert_matches_reference(summary["results"], reference)

    def test_resource_combination_boundaries(self) -> None:
        self.assertTrue(resource_pass(60.0, 250.0)["any_allowed_combination_pass"])
        self.assertTrue(resource_pass(40.0, 400.0)["any_allowed_combination_pass"])
        self.assertFalse(resource_pass(80.0, 350.0)["any_allowed_combination_pass"])
        self.assertFalse(resource_pass(50.0, 470.0)["any_allowed_combination_pass"])
        combo = resource_pass(70.0, 300.0)
        self.assertTrue(combo["allowed_combo_a_70s_300mib"])
        combo_b = resource_pass(45.0, 460.0)
        self.assertTrue(combo_b["allowed_combo_b_45s_460mib"])

    def test_mask_aliases_and_missing_spans(self) -> None:
        payload = {
            "record_id": "ALIAS-1",
            "batch_id": "GX01",
            "sequence": [1.0, 2.0, 3.0, 4.0, 5.0],
            "valid_mask": [True, True, False, True, True],
            "missing_spans": [[2, 3]],
        }
        record = parse_record(payload, source_index=0)
        self.assertEqual(record.valid_steps, 4)
        result = self.model.infer_batch([record])[0]
        self.assertEqual(result["invalid_positions_counted"], 0)
        with self.assertRaises(CorpusError):
            parse_record(
                {"record_id": "X", "batch_id": "B", "values": [1.0], "mask": [True, False]},
                source_index=0,
            )

    def test_cli_end_to_end(self) -> None:
        out = self.root / "cli"
        completed = subprocess.run(
            [
                sys.executable,
                "-m",
                "bindingqc",
                "all",
                "--root",
                str(out),
                "--batch-size",
                "17",
            ],
            cwd=Path(__file__).resolve().parents[1],
            text=True,
            capture_output=True,
            timeout=120,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr + completed.stdout)
        summary = json.loads(completed.stdout)
        self.assertTrue(summary["pass"])
        report_path = out / "artifacts" / "sample_report.json"
        self.assertTrue(report_path.exists())
        report = json.loads(report_path.read_text(encoding="utf-8"))
        self.assertEqual(
            len(report["results"]), report["counts"]["unique_leaves"]
        )
        self.assertEqual(
            report["comparison"]["mismatch_count"], 0
        )
        self.assertTrue(report["resource"]["any_allowed_combination_pass"])


if __name__ == "__main__":
    unittest.main()
