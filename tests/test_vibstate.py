from __future__ import annotations

import json
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest

import numpy as np

from vibstate.generate import sample_records, _benchmark_lengths
from vibstate.model import (
    FixedVibrationModel,
    build_weights,
    load_config,
    weights_digest,
    write_model_config,
)
from vibstate.pipeline import _resource_band, _resource_pass, run_records
from vibstate.schema import (
    DuplicateRecordKeyError,
    iter_records,
    parse_record,
)


class VibstateAcceptanceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.temp = tempfile.TemporaryDirectory()
        cls.root = Path(cls.temp.name)
        cls.model_dir = cls.root / "model"
        cls.config = write_model_config(cls.model_dir, seed=777)
        cls.model = FixedVibrationModel.from_config(cls.config)
        cls.payloads = sample_records(seed=991)
        cls.records = [
            parse_record(payload, source_index=index)
            for index, payload in enumerate(cls.payloads)
        ]

    @classmethod
    def tearDownClass(cls) -> None:
        cls.temp.cleanup()

    def _reference_map(self, records=None):
        records = self.records if records is None else records
        return {row["record_key"]: row for row in self.model.infer_many_reference(records)}

    def _assert_matches_reference(self, results, reference):
        self.assertEqual({row["record_key"] for row in results}, set(reference))
        for result in results:
            expected = reference[result["record_key"]]
            self.assertEqual(result["device_id"], expected["device_id"])
            self.assertEqual(result["inspection_period"], expected["inspection_period"])
            self.assertEqual(result["state"], expected["state"])
            self.assertLessEqual(abs(result["confidence"] - expected["confidence"]), 1e-4)
            if result["pooled_value"] is None or expected["pooled_value"] is None:
                self.assertIsNone(result["pooled_value"])
                self.assertIsNone(expected["pooled_value"])
            else:
                self.assertLessEqual(abs(result["pooled_value"] - expected["pooled_value"]), 1e-4)
            self.assertEqual(result["invalid_positions_counted"], 0)
            self.assertEqual(result["valid_positions_used"], result["valid_cycles"])

    def test_fixed_weights_and_config_digest(self) -> None:
        loaded = load_config(self.config.path)
        self.assertTrue(loaded.weights_path.exists())
        with np.load(loaded.weights_path, allow_pickle=False) as payload:
            arrays = {name: np.asarray(payload[name]) for name in payload.files}
        self.assertEqual(weights_digest(arrays), loaded.expected_weights_digest)
        generated = build_weights(loaded.seed, loaded.feature_dim, loaded.hidden_dim, loaded.num_states)
        self.assertEqual(weights_digest(generated), loaded.expected_weights_digest)
        for array in (self.model.w1, self.model.b1, self.model.w2, self.model.b2):
            self.assertFalse(array.flags.writeable)

    def test_batch_sizes_match_single_record_reference(self) -> None:
        reference = self._reference_map()
        for batch_size in (8, 13, 17, 32, 64):
            with self.subTest(batch_size=batch_size):
                summary = run_records(self.records, self.model, batch_size=batch_size)
                self._assert_matches_reference(summary["results"], reference)
                self.assertEqual(len(summary["results"]), len(self.records))

    def test_order_invariance(self) -> None:
        baseline = run_records(self.records, self.model, batch_size=32)["results"]
        baseline_map = {row["record_key"]: row for row in baseline}
        shuffled = list(self.records)
        random.Random(20261211).shuffle(shuffled)
        for batch_size in (8, 19, 64):
            with self.subTest(batch_size=batch_size):
                rerun = run_records(shuffled, self.model, batch_size=batch_size)["results"]
                self.assertEqual(len(rerun), len(baseline))
                for row in rerun:
                    expected = baseline_map[row["record_key"]]
                    self.assertEqual(row["device_id"], expected["device_id"])
                    self.assertEqual(row["inspection_period"], expected["inspection_period"])
                    self.assertEqual(row["state"], expected["state"])
                    self.assertLessEqual(abs(row["confidence"] - expected["confidence"]), 1e-4)
                    if row["pooled_value"] is None or expected["pooled_value"] is None:
                        self.assertIsNone(row["pooled_value"])
                        self.assertIsNone(expected["pooled_value"])
                    else:
                        self.assertLessEqual(abs(row["pooled_value"] - expected["pooled_value"]), 1e-4)

    def test_mask_audit_and_effective_coverage(self) -> None:
        summary = run_records(self.records, self.model, batch_size=32)
        results = summary["results"]
        self.assertEqual(sum(row["valid_cycles"] for row in results), sum(r.valid_cycles for r in self.records))
        self.assertEqual(sum(row["valid_positions_used"] for row in results), sum(r.valid_cycles for r in self.records))
        self.assertEqual(sum(row["invalid_positions_counted"] for row in results), 0)
        self.assertGreater(summary["padding_positions"], 0)
        self.assertEqual(summary["missing_positions"], sum(r.invalid_cycles for r in self.records))
        for row in results:
            self.assertEqual(row["valid_cycles"] + row["ignored_invalid_positions"], row["position_count"])

    def test_head_middle_tail_missing_pooling(self) -> None:
        selected = [
            record
            for record in self.records
            if record.raw.get("case") in {"missing_head", "missing_middle", "missing_tail"}
        ]
        self.assertGreaterEqual(len(selected), 12)
        reference = self._reference_map(selected)
        summary = run_records(selected, self.model, batch_size=8)
        self._assert_matches_reference(summary["results"], reference)
        for result in summary["results"]:
            self.assertGreater(result["ignored_invalid_positions"], 0)
            self.assertEqual(result["invalid_positions_counted"], 0)

    def test_empty_and_single_cycle_are_undecidable(self) -> None:
        summary = run_records(self.records, self.model, batch_size=32)
        edge = [row for row in summary["results"] if row["valid_cycles"] <= 1]
        self.assertEqual(len(edge), 5)
        for row in edge:
            self.assertEqual(row["state"], "undecidable")
            self.assertEqual(row["status"], "undecidable")
            self.assertIsNone(row["state_index"])
            self.assertEqual(row["decision"], "undecidable")
            self.assertEqual(row["confidence"], 0.0)
            self.assertEqual(row["decision_reason"], "insufficient_valid_cycles")
        empty = [row for row in edge if row["valid_cycles"] == 0]
        self.assertEqual(len(empty), 2)
        for row in empty:
            self.assertIsNone(row["pooled_value"])

    def test_identity_prefix_and_duplicate_device_number(self) -> None:
        summary = run_records(self.records, self.model, batch_size=8)
        prefix_rows = [row for row in summary["results"] if str(row["device_id"]).startswith("PREFIX-1")]
        self.assertGreaterEqual(len(prefix_rows), 5)
        same_device = [row for row in summary["results"] if row["device_id"] == "PREFIX-1"]
        self.assertEqual(len(same_device), 2)
        self.assertEqual(len({row["inspection_period"] for row in same_device}), 2)
        explicit = [row for row in summary["results"] if row["record_id"] == "explicit-record-1001"]
        self.assertEqual(len(explicit), 1)
        self.assertTrue(explicit[0]["record_key"].startswith("record_id:"))
        self.assertEqual(len({row["record_key"] for row in summary["results"]}), len(self.records))

    def test_duplicate_identity_is_rejected_not_merged(self) -> None:
        payload = {
            "device_id": "DUP",
            "inspection_period": "P",
            "values": [1.0, 2.0, 3.0],
            "mask": [True, True, True],
        }
        path = self.root / "duplicate.jsonl"
        path.write_text(json.dumps(payload) + "\n" + json.dumps(payload) + "\n", encoding="utf-8")
        with self.assertRaises(DuplicateRecordKeyError):
            list(iter_records(path))

        payload_a = dict(payload, record_id="a")
        payload_b = dict(payload, record_id="b")
        path.write_text(json.dumps(payload_a) + "\n" + json.dumps(payload_b) + "\n", encoding="utf-8")
        rows = list(iter_records(path))
        self.assertEqual(len(rows), 2)
        self.assertNotEqual(rows[0].key, rows[1].key)

    def test_missing_spans_metadata_does_not_enter_pooling(self) -> None:
        row = next(record for record in self.records if record.raw.get("case") == "missing_spans_metadata")
        self.assertEqual(int(row.valid.sum()), 700 - 70 - 40)
        result = self.model.infer_batch([row])[0]
        expected = np.mean(row.values[row.valid])
        self.assertAlmostEqual(result["pooled_value"], float(expected), places=12)
        self.assertEqual(result["invalid_positions_counted"], 0)

    def test_benchmark_lengths_have_exact_target_average(self) -> None:
        for devices, target in ((4000, 512), (4000, 2048), (64, 512), (127, 2048)):
            lengths = _benchmark_lengths(devices, target)
            self.assertEqual(len(lengths), devices)
            self.assertEqual(sum(lengths), devices * target)
            self.assertEqual(lengths[0], 0)
            self.assertIn(1, lengths)
            self.assertGreaterEqual(max(lengths), target)

    def test_resource_combination_boundaries(self) -> None:
        band_512 = _resource_band(512)
        self.assertTrue(_resource_pass(100.0, 250.0, band_512)["base_pass"])
        self.assertTrue(_resource_pass(140.0, 350.0, band_512)["relaxed_memory_band_pass"])
        self.assertFalse(_resource_pass(140.0, 250.0, band_512)["any_allowed_combination_pass"])
        self.assertTrue(_resource_pass(80.0, 290.0, band_512)["fast_time_band_pass"])

        band_2048 = _resource_band(2048)
        self.assertTrue(_resource_pass(250.0, 500.0, band_2048)["base_pass"])
        self.assertTrue(_resource_pass(360.0, 600.0, band_2048)["relaxed_memory_band_pass"])
        self.assertFalse(_resource_pass(360.0, 400.0, band_2048)["any_allowed_combination_pass"])
        self.assertTrue(_resource_pass(210.0, 470.0, band_2048)["fast_time_band_pass"])

    def test_cli_end_to_end(self) -> None:
        out = self.root / "cli"
        completed = subprocess.run(
            [
                sys.executable,
                "-m",
                "vibstate",
                "all",
                "--root",
                str(out),
                "--batch-size",
                "17",
            ],
            cwd=Path(__file__).resolve().parents[1],
            text=True,
            capture_output=True,
            timeout=60,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr + completed.stdout)
        summary = json.loads(completed.stdout)
        self.assertTrue(summary["pass"])
        self.assertTrue((out / "artifacts" / "sample_report.json").exists())
        self.assertEqual(summary["follow_up"]["total"], 57)
        report = json.loads((out / "artifacts" / "sample_report.json").read_text(encoding="utf-8"))
        self.assertEqual(len(report["follow_up_list"]), 57)
        self.assertEqual(len({row["record_key"] for row in report["follow_up_list"]}), 57)
        for row in report["follow_up_list"]:
            self.assertTrue({"device_id", "inspection_period", "state", "confidence", "decision"} <= set(row))


if __name__ == "__main__":
    unittest.main()
