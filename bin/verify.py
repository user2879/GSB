#!/usr/bin/env python3
"""Acceptance checks for the port tension embedding batch ledger."""

from __future__ import annotations

import csv
import json
import os
import statistics
import subprocess
import sys
import time
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, os.fspath(ROOT))

from portgrad.engine import run_pipeline
from portgrad.model import load_model


LIMITS = (
    ("A", 9000.0, 220.0),
    ("B", 4500.0, 140.0),
    ("C", 15000.0, 320.0),
)


def read_csv(path: Path):
    with path.open(newline="") as fh:
        return list(csv.DictReader(fh))


def vector_from_row(row, prefix, count):
    return np.asarray([float(row[f"{prefix}_{k}"]) for k in range(count)],
                      dtype=np.float64)


def relative_l2(got, expected):
    denominator = float(np.linalg.norm(expected))
    if denominator == 0.0:
        denominator = 1e-300
    return float(np.linalg.norm(got - expected) / denominator)


def compare_index_scope(got_path: Path, ref_path: Path, dim: int):
    got = {int(row["embedding_index"]): row
           for row in read_csv(got_path)}
    ref = {int(row["embedding_index"]): row
           for row in read_csv(ref_path)}
    missing = len(set(ref) - set(got))
    extra = len(set(got) - set(ref))
    bad = 0
    max_relative = 0.0
    hit_mismatch = 0
    for index in set(got) & set(ref):
        if int(got[index]["hit_count"]) != int(ref[index]["hit_count"]):
            hit_mismatch += 1
        relative = relative_l2(
            vector_from_row(got[index], "contribution_dim", dim),
            vector_from_row(ref[index], "contribution_dim", dim))
        max_relative = max(max_relative, relative)
        if relative > 1e-5:
            bad += 1
    effective = max(len(ref), 1)
    return {
        "index_missing": missing,
        "index_extra": extra,
        "index_hit_mismatch": hit_mismatch,
        "bad_index_count": bad + missing + extra + hit_mismatch,
        "bad_index_ratio": (bad + missing + extra + hit_mismatch) / effective,
        "max_relative_deviation": max_relative,
        "valid_hit_indices": len(ref),
        "ok": (missing == 0 and extra == 0 and hit_mismatch == 0
               and bad <= 0.001 * effective and max_relative <= 1e-5),
    }


def parse_encoded_contributions(text: str, dim: int):
    parsed = {}
    if not text:
        return parsed
    for item in text.split("|"):
        index_text, values_text = item.split(":", 1)
        values = np.fromstring(values_text.replace(",", " "), sep=" ")
        if values.size != dim:
            raise ValueError("encoded contribution has wrong dimension")
        parsed[int(index_text)] = values
    return parsed


def compare_cable_scope(got_path: Path, ref_path: Path, dim: int):
    got = {int(row["cable_id"]): row for row in read_csv(got_path)}
    ref = {int(row["cable_id"]): row for row in read_csv(ref_path)}
    scalar_fields = (
        "window_count", "valid_window_count", "valid_observation_count",
        "hit_count", "empty_mask_count", "single_sample_count",
        "rejected_window_count", "duplicate_window_count",
        "embedding_index_count",
    )
    scalar_mismatch = 0
    index_set_mismatch = 0
    max_relative = 0.0
    bad_indices = 0
    total_indices = 0
    for cable in set(got) | set(ref):
        if cable not in got or cable not in ref:
            scalar_mismatch += 1
            continue
        for field in scalar_fields:
            if int(got[cable][field]) != int(ref[cable][field]):
                scalar_mismatch += 1
        got_vectors = parse_encoded_contributions(
            got[cable]["index_contributions"], dim)
        ref_vectors = parse_encoded_contributions(
            ref[cable]["index_contributions"], dim)
        if set(got_vectors) != set(ref_vectors):
            index_set_mismatch += 1
        for index in set(got_vectors) & set(ref_vectors):
            total_indices += 1
            relative = relative_l2(got_vectors[index], ref_vectors[index])
            max_relative = max(max_relative, relative)
            if relative > 1e-5:
                bad_indices += 1
    return {
        "cable_set_equal": set(got) == set(ref),
        "cable_count": len(ref),
        "cable_scalar_mismatch": scalar_mismatch,
        "cable_index_set_mismatch": index_set_mismatch,
        "cable_bad_index_contributions": bad_indices,
        "cable_index_contribution_entries": total_indices,
        "cable_max_relative_deviation": max_relative,
        "ok": (set(got) == set(ref) and scalar_mismatch == 0
               and index_set_mismatch == 0 and bad_indices == 0),
    }


def compare_windows(got_path: Path, ref_path: Path):
    got_rows = read_csv(got_path)
    ref_rows = read_csv(ref_path)
    got = {int(row["record_id"]): row for row in got_rows}
    ref = {int(row["record_id"]): row for row in ref_rows}
    missing = len(set(ref) - set(got))
    extra = len(set(got) - set(ref))
    status_mismatch = 0
    attribution_mismatch = 0
    dedup_mismatch = 0
    counted_mismatch = 0
    max_confidence_diff = 0.0
    for record_id in set(got) & set(ref):
        left = got[record_id]
        right = ref[record_id]
        if (left["observation_status"] != right["observation_status"]
                or left["reason_category"] != right["reason_category"]):
            status_mismatch += 1
        if (left["batch_id"] != right["batch_id"]
                or left["window_id"] != right["window_id"]
                or left["cable_id"] != right["cable_id"]
                or int(left["n_valid"]) != int(right["n_valid"])
                or int(left["window_length"]) != int(right["window_length"])):
            attribution_mismatch += 1
        if (left["dedup_disposition"] != right["dedup_disposition"]
                or int(left["counted_in_ledger"])
                != int(right["counted_in_ledger"])
                or left["owner_record_id"] != right["owner_record_id"]
                or left["owner_batch_id"] != right["owner_batch_id"]):
            dedup_mismatch += 1
        if bool(int(left["counted_in_ledger"])) != bool(int(right["counted_in_ledger"])):
            counted_mismatch += 1
        if left["observation_status"] == "NORMAL":
            if left["state"] == "" or right["state"] == "":
                status_mismatch += 1
            elif int(left["state"]) != int(right["state"]):
                status_mismatch += 1
            if left["confidence"] == "" or right["confidence"] == "":
                status_mismatch += 1
            else:
                max_confidence_diff = max(
                    max_confidence_diff,
                    abs(float(left["confidence"]) - float(right["confidence"])))
        elif left["observation_status"] in ("EMPTY_MASK", "SINGLE_SAMPLE"):
            if left["cable_id"] == "":
                attribution_mismatch += 1
            if int(left["counted_in_ledger"]) != 0:
                counted_mismatch += 1
    return {
        "window_missing": missing,
        "window_extra": extra,
        "window_status_mismatch": status_mismatch,
        "window_attribution_mismatch": attribution_mismatch,
        "window_dedup_mismatch": dedup_mismatch,
        "window_counted_mismatch": counted_mismatch,
        "max_confidence_diff": max_confidence_diff,
        "anomaly_explicit_count": sum(
            1 for row in got_rows
            if row["observation_status"] in ("EMPTY_MASK", "SINGLE_SAMPLE")),
        "ok": (missing == 0 and extra == 0 and status_mismatch == 0
               and attribution_mismatch == 0 and dedup_mismatch == 0
               and counted_mismatch == 0 and max_confidence_diff <= 1e-12),
    }


def compare_rejections(got_path: Path, ref_path: Path):
    got = {(row["batch_id"], int(row["record_id"])): row
           for row in read_csv(got_path)}
    ref = {(row["batch_id"], int(row["record_id"])): row
           for row in read_csv(ref_path)}
    missing = len(set(ref) - set(got))
    extra = len(set(got) - set(ref))
    missing_batch = 0
    missing_reason = 0
    for key in set(got) & set(ref):
        if got[key]["batch_id"] == "":
            missing_batch += 1
        if got[key]["reason_category"] == "":
            missing_reason += 1
    zero_length = sum(1 for row in got.values()
                      if "LENGTH_ZERO" in row["reason_category"])
    nonfinite = sum(1 for row in got.values()
                    if "NONFINITE_TENSION" in row["reason_category"])
    missing_cable = sum(1 for row in got.values()
                        if "MISSING_CABLE_ID" in row["reason_category"])
    return {
        "rejection_missing": missing,
        "rejection_extra": extra,
        "rejection_missing_batch": missing_batch,
        "rejection_missing_reason": missing_reason,
        "rejected_length_zero": zero_length,
        "rejected_nonfinite": nonfinite,
        "rejected_missing_cable": missing_cable,
        "ok": (missing == 0 and extra == 0 and missing_batch == 0
               and missing_reason == 0 and zero_length > 0 and nonfinite > 0
               and missing_cable > 0),
    }


def compare_availability(got_path: Path, ref_path: Path):
    got = {int(row["cable_id"]): row for row in read_csv(got_path)}
    ref = {int(row["cable_id"]): row for row in read_csv(ref_path)}
    false_judgements = 0
    missing_reason = 0
    for cable in set(got) | set(ref):
        if cable not in got or cable not in ref:
            false_judgements += 1
            continue
        if (int(got[cable]["usable"]) != int(ref[cable]["usable"])
                or int(got[cable]["valid_window_count"])
                != int(ref[cable]["valid_window_count"])
                or int(got[cable]["valid_observation_count"])
                != int(ref[cable]["valid_observation_count"])
                or int(got[cable]["unique_index_count"])
                != int(ref[cable]["unique_index_count"])):
            false_judgements += 1
        if int(got[cable]["usable"]) == 0 and got[cable]["reason_category"] == "":
            missing_reason += 1
    return {
        "availability_false_judgements": false_judgements,
        "availability_missing_reason": missing_reason,
        "ok": false_judgements == 0 and missing_reason == 0,
    }


def compare_duplicates(got_path: Path, ref_path: Path, window_path: Path):
    got = read_csv(got_path)
    ref = read_csv(ref_path)
    got_keys = [(row["batch_id"], int(row["record_id"])) for row in got]
    ref_keys = [(row["batch_id"], int(row["record_id"])) for row in ref]
    coverage_mismatch = len(set(got_keys) ^ set(ref_keys))
    disposition_mismatch = 0
    counted_mismatch = 0
    contradictory = 0
    row_by_key = {(row["batch_id"], int(row["record_id"])): row
                  for row in got}
    window_rows = read_csv(window_path)
    windows_by_key = {(row["batch_id"], int(row["record_id"])): row
                      for row in window_rows}
    for key in set(got_keys) & set(ref_keys):
        if row_by_key[key]["disposition"] != next(
                row["disposition"] for row in ref
                if (row["batch_id"], int(row["record_id"])) == key):
            disposition_mismatch += 1
        window = windows_by_key.get(key)
        if window is None:
            contradictory += 1
        else:
            if int(row_by_key[key]["counted_in_ledger"]) != int(
                    window["counted_in_ledger"]):
                counted_mismatch += 1
            if (int(row_by_key[key]["counted_in_ledger"]) == 1
                    and row_by_key[key]["disposition"]
                    != "FIRST_OWNER_COUNTED"):
                contradictory += 1
            if row_by_key[key]["disposition"] == "DUPLICATE_SUPPRESSED" \
                    and int(row_by_key[key]["counted_in_ledger"]) != 0:
                contradictory += 1
    # Every occurrence of every repeated window must appear in the ledger.
    by_window = defaultdict(list)
    for row in window_rows:
        by_window[int(row["window_id"])].append(row)
    expected_repeat_occurrences = sum(
        len(rows) for rows in by_window.values() if len(rows) > 1)
    return {
        "duplicate_ledger_entries": len(got),
        "duplicate_expected_entries": len(ref),
        "duplicate_window_occurrences": expected_repeat_occurrences,
        "duplicate_coverage_mismatch": coverage_mismatch,
        "duplicate_disposition_mismatch": disposition_mismatch,
        "duplicate_counted_mismatch": counted_mismatch,
        "duplicate_contradictory": contradictory,
        "ok": (coverage_mismatch == 0 and disposition_mismatch == 0
               and counted_mismatch == 0 and contradictory == 0
               and len(got) == expected_repeat_occurrences),
    }


def compare_batch_coverage(profile: Path, out_dir: Path):
    reference = {
        (row["batch_id"], int(row["cable_id"]))
        for row in read_csv(profile / "reference" / "batch_cable_sets.csv")}
    got = {
        (row["batch_id"], int(row["cable_id"]))
        for row in read_csv(out_dir / "batch_cable_sets.csv")}
    missing = len(reference - got)
    extra = len(got - reference)
    summaries = defaultdict(set)
    for path in (out_dir / "batches").glob("*/cable_summary.csv"):
        for row in read_csv(path):
            summaries[row["batch_id"]].add(int(row["cable_id"]))
    summary_missing = 0
    for batch_id, cables in summaries.items():
        expected = {cable for batch, cable in reference if batch == batch_id}
        summary_missing += len(expected - cables)
    return {
        "batch_cable_set_missing": missing,
        "batch_cable_set_extra": extra,
        "batch_summary_missing_cables": summary_missing,
        "ok": missing == 0 and extra == 0 and summary_missing == 0,
    }


def verify_quality(profile_name: str, run: bool = True):
    profile = ROOT / "data" / profile_name
    model_path = ROOT / "data" / "frozen_model.npz"
    out_dir = ROOT / "output" / profile_name
    if run:
        run_subprocess(profile, model_path, out_dir)
    model = load_model(model_path)
    ref_root = profile / "reference"
    index_global = compare_index_scope(
        out_dir / "index_summary.csv", ref_root / "index_reference.csv",
        model.embedding_dim)
    cable_global = compare_cable_scope(
        out_dir / "cable_summary.csv", ref_root / "cable_reference.csv",
        model.embedding_dim)
    windows = compare_windows(out_dir / "window_results.csv",
                              ref_root / "window_reference.csv")
    rejections = compare_rejections(out_dir / "rejections.csv",
                                    ref_root / "rejections.csv")
    availability = compare_availability(
        out_dir / "availability.csv", ref_root / "availability_reference.csv")
    duplicates = compare_duplicates(
        out_dir / "duplicate_ledger.csv", ref_root / "duplicate_reference.csv",
        out_dir / "window_results.csv")
    coverage = compare_batch_coverage(profile, out_dir)

    batch_index = []
    batch_cable = []
    batch_availability = []
    for ref_path in sorted((ref_root / "batches").glob("*/index_summary.csv")):
        batch_id = ref_path.parent.name
        got_path = out_dir / "batches" / batch_id / "index_summary.csv"
        batch_index.append(compare_index_scope(
            got_path, ref_path, model.embedding_dim))
        batch_cable.append(compare_cable_scope(
            out_dir / "batches" / batch_id / "cable_summary.csv",
            ref_path.parent / "cable_summary.csv", model.embedding_dim))
        batch_availability.append(compare_availability(
            out_dir / "batches" / batch_id / "availability.csv",
            ref_path.parent / "availability.csv"))

    global_cables = {int(row["cable_id"]): row
                     for row in read_csv(out_dir / "cable_summary.csv")}
    global_availability = {int(row["cable_id"]): row
                           for row in read_csv(out_dir / "availability.csv")}
    thin_cables = [cable for cable, row in global_cables.items()
                   if int(row["valid_window_count"]) < 8]
    thick_cables = [cable for cable, row in global_cables.items()
                    if int(row["valid_window_count"]) > 800]
    thin_ok = all(int(global_availability[c]["usable"]) == 0
                  and global_availability[c]["reason_category"] != ""
                  for c in thin_cables)
    thick_ok = all(int(global_availability[c]["usable"]) == 1
                   for c in thick_cables)

    quality_ok = (
        index_global["ok"] and cable_global["ok"] and windows["ok"]
        and rejections["ok"] and availability["ok"] and duplicates["ok"]
        and coverage["ok"] and all(item["ok"] for item in batch_index)
        and all(item["ok"] for item in batch_cable)
        and all(item["ok"] for item in batch_availability)
        and thin_ok and thick_ok and bool(thin_cables)
        and bool(thick_cables))
    return {
        "quality_ok": quality_ok,
        "index_global": index_global,
        "cable_global": cable_global,
        "windows": windows,
        "rejections": rejections,
        "availability": availability,
        "duplicates": duplicates,
        "batch_coverage": coverage,
        "batch_index": batch_index,
        "batch_cable": batch_cable,
        "batch_availability": batch_availability,
        "thin_cable_count": len(thin_cables),
        "thick_cable_count": len(thick_cables),
        "thin_and_thick_ok": thin_ok and thick_ok,
    }


def run_subprocess(profile: Path, model: Path, out_dir: Path):
    env = dict(os.environ)
    env.update({"OPENBLAS_NUM_THREADS": "1", "OMP_NUM_THREADS": "1",
                "MKL_NUM_THREADS": "1"})
    subprocess.run(
        [sys.executable, os.fspath(ROOT / "bin" / "run_batch.py"),
         "--profile-dir", os.fspath(profile),
         "--model", os.fspath(model),
         "--out-dir", os.fspath(out_dir), "--json"],
        check=True, env=env, stdout=subprocess.DEVNULL)
    with (out_dir / "run_report.json").open() as fh:
        return json.load(fh)


def verify_performance():
    profile = ROOT / "data" / "large"
    model = ROOT / "data" / "frozen_model.npz"
    # One warm-up removes first-run page-cache and import effects; every measured
    # run is still a fresh single process and includes its own model/data load.
    run_subprocess(profile, model, ROOT / "output" / "perf_warmup")
    runs = []
    for attempt in range(5):
        report = run_subprocess(
            profile, model, ROOT / "output" / f"perf_{attempt}")
        runs.append({
            "throughput": report["throughput_windows_per_second"],
            "peak_rss_mib": report["peak_rss_mib"],
            "elapsed_seconds": report["elapsed_seconds"],
            "input_process_seconds": report.get("input_process_seconds"),
            "output_write_seconds": report.get("output_write_seconds"),
        })
    passing = []
    for name, minimum_throughput, maximum_rss in LIMITS:
        for run in runs:
            if (run["throughput"] >= minimum_throughput
                    and run["peak_rss_mib"] <= maximum_rss):
                passing.append(name)
                break
    median_throughput = statistics.median(
        run["throughput"] for run in runs)
    median_rss = statistics.median(run["peak_rss_mib"] for run in runs)
    return {
        "runs": runs,
        "median_throughput": median_throughput,
        "median_peak_rss_mib": median_rss,
        "passing_combinations": sorted(set(passing)),
        "ok": bool(passing),
    }


def main():
    started = time.perf_counter()
    model_path = ROOT / "data" / "frozen_model.npz"
    if not model_path.exists():
        subprocess.run([sys.executable, os.fspath(ROOT / "bin" / "build_assets.py")],
                       check=True)
    for profile in ("quality", "large"):
        if not (ROOT / "data" / profile / "reference" / "index_reference.csv").exists():
            subprocess.run(
                [sys.executable, os.fspath(ROOT / "bin" / "build_reference.py")],
                check=True)
            break
    report = {}
    quality_ok = True
    for profile in ("quality", "large"):
        result = verify_quality(profile)
        report[profile] = result
        quality_ok = quality_ok and result["quality_ok"]
    performance = verify_performance()
    report["performance"] = performance
    report["all_quality_ok"] = quality_ok
    report["acceptance_ok"] = quality_ok and performance["ok"]
    report["verification_seconds"] = time.perf_counter() - started
    destination = ROOT / "output" / "verification_report.json"
    destination.parent.mkdir(parents=True, exist_ok=True)
    with destination.open("w") as fh:
        json.dump(report, fh, indent=2, sort_keys=True)

    for profile in ("quality", "large"):
        item = report[profile]
        print(f"== {profile} == quality_ok={item['quality_ok']}")
        print("  index:", json.dumps(item["index_global"], sort_keys=True))
        print("  cable:", json.dumps(item["cable_global"], sort_keys=True))
        print("  windows:", json.dumps(item["windows"], sort_keys=True))
        print("  reject:", json.dumps(item["rejections"], sort_keys=True))
        print("  availability:", json.dumps(item["availability"], sort_keys=True))
        print("  duplicates:", json.dumps(item["duplicates"], sort_keys=True))
        print("  coverage:", json.dumps(item["batch_coverage"], sort_keys=True))
    print("== performance ==")
    for run in performance["runs"]:
        print("  throughput={:.1f} win/s rss={:.1f} MiB elapsed={:.3f}s".format(
            run["throughput"], run["peak_rss_mib"], run["elapsed_seconds"]))
    print("  median throughput={:.1f} win/s rss={:.1f} MiB".format(
        performance["median_throughput"], performance["median_peak_rss_mib"]))
    print("  passing combinations:", performance["passing_combinations"])
    print("ACCEPTANCE_OK=", report["acceptance_ok"])
    sys.exit(0 if report["acceptance_ok"] else 1)


if __name__ == "__main__":
    main()
