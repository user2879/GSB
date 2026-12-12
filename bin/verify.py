#!/usr/bin/env python3
"""Acceptance verifier for requirements 1-8.

Quality checks run in-process against the single-window reference lists;
throughput and peak resident memory are measured in fresh subprocesses so the
peak reflects one pipeline run rather than the whole verifier.
"""

import csv
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from spectral.corpus import StreamingCorpus
from spectral.features import infer_batch
from spectral.frozen_model import N_CLASSES, load_model
from spectral.pipeline import run_pipeline

GROUP_A = (16, 24, 32, 48)
GROUP_B = (64, 96, 128)
POSITION_BATCHES = (17, 64, 128)
LIMITS = {
    "A": {"min_throughput": 900.0, "max_rss_mib": 256.0},
    "B": {"min_throughput": 1500.0, "max_rss_mib": 400.0},
}


def _read_csv(path):
    with open(path, newline="") as fh:
        return list(csv.DictReader(fh))


def _quality_checks(profile_dir, model_path, out_dir):
    ref = {int(r["record_id"]): r
           for r in _read_csv(os.path.join(
               profile_dir, "reference", "window_reference.csv"))}
    got = {int(r["record_id"]): r
           for r in _read_csv(os.path.join(out_dir, "window_results.csv"))}
    assert set(ref) == set(got), "record id set mismatch"
    total = len(ref)

    flips = 0
    max_conf_diff = 0.0
    misassigned = 0
    missing_status = 0
    unsupported_in_summary = 0
    duplicate_counted = 0
    identity_owner = {}

    for record_id, row in got.items():
        ref_row = ref[record_id]
        if int(row["pred_class"]) != int(ref_row["ref_class"]):
            flips += 1
        diff = abs(float(row["confidence"]) - float(ref_row["ref_confidence"]))
        max_conf_diff = max(max_conf_diff, diff)
        if (int(row["station_id"]), int(row["seq"])) != (
                int(ref_row["station_id"]), int(ref_row["seq"])):
            misassigned += 1
        if row["status"] not in ("NORMAL", "EMPTY", "SINGLE"):
            missing_status += 1
        if row["status"] in ("EMPTY", "SINGLE") and int(row["n_valid"]) >= 2:
            missing_status += 1
        key = (int(row["station_id"]), int(row["seq"]))
        if key in identity_owner:
            if int(row["is_duplicate"]) != 1 or int(row["unique_in_ledger"]) != 0:
                duplicate_counted += 1
        else:
            identity_owner[key] = record_id
            if int(row["is_duplicate"]) == 1 or int(row["unique_in_ledger"]) != 1:
                duplicate_counted += 1
        if int(row["n_valid"]) < 2 and row["status"] == "NORMAL":
            unsupported_in_summary += 1

    # Explicit anomaly conclusions must carry their station, every one of them.
    anomaly_rows = [r for r in got.values()
                    if r["status"] in ("EMPTY", "SINGLE")]
    missing_status += sum(1 for r in anomaly_rows if r["station_id"] == "")

    # Repeated transmissions must keep the exact same class and confidence.
    dup_mismatch = 0
    for row in got.values():
        if int(row["is_duplicate"]) == 1:
            donor = got[int(row["duplicate_of"])]
            if row["pred_class"] != donor["pred_class"]:
                dup_mismatch += 1
            if float(row["confidence"]) != float(donor["confidence"]):
                dup_mismatch += 1

    # Position invariance: re-run the same windows at three batch positions.
    position_diff = _position_invariance(profile_dir, model_path, out_dir)

    # Station ledger vs reference, including the class distribution.
    ref_summary = {int(r["station_id"]): r
                   for r in _read_csv(os.path.join(
                       profile_dir, "reference", "station_reference.csv"))}
    got_summary = {int(r["station_id"]): r
                   for r in _read_csv(os.path.join(out_dir, "station_summary.csv"))}
    assert set(ref_summary) == set(got_summary), "station set mismatch"
    summary_delta = 0
    distribution_mismatch = 0
    for station_id, ref_row in ref_summary.items():
        got_row = got_summary[station_id]
        for field in ("valid_window_count", "empty_window_count",
                      "single_window_count", "duplicate_record_count"):
            if int(got_row[field]) != int(ref_row[field]):
                summary_delta += 1
        class_total = sum(int(got_row[f"class_{k}_count"])
                          for k in range(N_CLASSES))
        if class_total != int(got_row["valid_window_count"]):
            distribution_mismatch += 1
        for k in range(N_CLASSES):
            if int(got_row[f"class_{k}_count"]) != int(
                    ref_row[f"class_{k}_count"]):
                distribution_mismatch += 1

    # Arithmetic identity from requirement 4.
    unique_identities = len(identity_owner)
    info = json.load(open(os.path.join(profile_dir, "meta.json")))
    expected_valid = (
        unique_identities
        - sum(1 for r in got.values()
              if int(r["unique_in_ledger"]) == 1
              and r["status"] == "EMPTY")
        - sum(1 for r in got.values()
              if int(r["unique_in_ledger"]) == 1
              and r["status"] == "SINGLE")
    )
    valid_total = sum(int(r["valid_window_count"]) for r in got_summary.values())
    identity_ok = valid_total == expected_valid
    if info["n_originals"] - info["n_empty"] - info["n_single"] != expected_valid:
        identity_ok = False

    return {
        "n_windows": total,
        "flip_limit": max(1, int(total * 0.005)),
        "flips": flips,
        "max_confidence_diff": max_conf_diff,
        "misassigned": misassigned,
        "position_diff": position_diff,
        "anomaly_missing": missing_status,
        "unsupported_in_summary": unsupported_in_summary,
        "duplicate_counted": duplicate_counted,
        "duplicate_answer_mismatch": dup_mismatch,
        "summary_delta": summary_delta,
        "distribution_mismatch": distribution_mismatch,
        "identity_identity_ok": identity_ok,
        "valid_window_total": valid_total,
        "unique_identities": unique_identities,
    }


def _position_invariance(profile_dir, model_path, out_dir):
    model = load_model(model_path)
    baseline = {int(r["record_id"]): (r["pred_class"], r["confidence"])
                for r in _read_csv(os.path.join(out_dir, "window_results.csv"))}
    diffs = 0
    with StreamingCorpus(profile_dir) as corpus:
        total = len(corpus)
        for batch_size in POSITION_BATCHES:
            answers = {}
            for x, mask, rows in corpus.iter_batches(batch_size):
                classes, confidence, _ = infer_batch(x, mask, model)
                for slot, row in enumerate(rows):
                    answers[int(row["record_id"])] = (
                        str(int(classes[slot])), str(float(confidence[slot])))
            for record_id, answer in answers.items():
                if answer != baseline[record_id]:
                    diffs += 1
    return diffs


def _run_subprocess(profile_dir, model_path, batch_size, out_dir):
    script = os.path.join(ROOT, "bin", "run_batch.py")
    env = dict(os.environ, OMP_NUM_THREADS="1",
               OPENBLAS_NUM_THREADS="1", MKL_NUM_THREADS="1")
    subprocess.run(
        [sys.executable, script, "--profile-dir", profile_dir,
         "--model", model_path, "--batch-size", str(batch_size),
         "--out-dir", out_dir],
        check=True, env=env, stdout=subprocess.PIPE,
    )
    return json.load(open(os.path.join(out_dir, "run_report.json")))


def _sweep(profile_dir, model_path, profile_name):
    sweep = {}
    group_pass = {"A": False, "B": False}
    group_detail = {}
    for group, sizes in (("A", GROUP_A), ("B", GROUP_B)):
        limit = LIMITS[group]
        group_detail[group] = []
        group_ok = True
        for batch_size in sizes:
            out_dir = os.path.join(
                ROOT, "output", profile_name, f"bs{batch_size}")
            report = _run_subprocess(
                profile_dir, model_path, batch_size, out_dir)
            entry = {
                "batch_size": batch_size,
                "throughput": report["throughput_windows_per_second"],
                "peak_rss_mib": report["peak_rss_mib"],
                "elapsed_seconds": report["elapsed_seconds"],
                "meets_throughput":
                    report["throughput_windows_per_second"]
                    >= limit["min_throughput"],
                "meets_rss":
                    report["peak_rss_mib"] <= limit["max_rss_mib"],
            }
            entry["pass"] = entry["meets_throughput"] and entry["meets_rss"]
            group_detail[group].append(entry)
            group_ok = group_ok and entry["pass"]
        group_pass[group] = group_ok
    sweep["groups"] = group_detail
    sweep["any_group_pass"] = any(group_pass.values())
    sweep["group_pass"] = group_pass
    return sweep


def main():
    model_path = os.path.join(ROOT, "data", "frozen_model.npz")
    overall = {}
    all_quality_ok = True
    for profile_name in ("small", "large"):
        profile_dir = os.path.join(ROOT, "data", profile_name)
        canonical_out = os.path.join(
            ROOT, "output", profile_name, "canonical_bs32")
        run_pipeline(profile_dir, model_path, 32, canonical_out)
        quality = _quality_checks(
            profile_dir, model_path, canonical_out)
        quality_ok = (
            quality["flips"] <= quality["flip_limit"]
            and quality["max_confidence_diff"] <= 1e-4
            and quality["misassigned"] == 0
            and quality["position_diff"] == 0
            and quality["anomaly_missing"] == 0
            and quality["unsupported_in_summary"] == 0
            and quality["duplicate_counted"] == 0
            and quality["duplicate_answer_mismatch"] == 0
            and quality["summary_delta"] == 0
            and quality["distribution_mismatch"] == 0
            and quality["identity_identity_ok"]
        )
        all_quality_ok = all_quality_ok and quality_ok
        sweep = _sweep(profile_dir, model_path, profile_name)
        overall[profile_name] = {
            "quality": quality,
            "quality_ok": quality_ok,
            "performance": sweep,
        }

    overall["all_quality_ok"] = all_quality_ok
    overall["acceptance_ok"] = (
        all_quality_ok
        and all(v["performance"]["any_group_pass"]
                for k, v in overall.items() if isinstance(v, dict))
    )
    out_path = os.path.join(ROOT, "output", "verification_report.json")
    with open(out_path, "w") as fh:
        json.dump(overall, fh, indent=2)

    for profile_name, part in overall.items():
        if not isinstance(part, dict):
            continue
        q = part["quality"]
        print(f"== {profile_name} ==")
        print(f"  quality_ok={part['quality_ok']} flips={q['flips']}/"
              f"{q['flip_limit']} conf_diff={q['max_confidence_diff']:.2e} "
              f"misassigned={q['misassigned']} position_diff={q['position_diff']}")
        print(f"  anomalies missing={q['anomaly_missing']} "
              f"unsupported={q['unsupported_in_summary']} "
              f"dup_counted={q['duplicate_counted']} "
              f"dup_answer_mismatch={q['duplicate_answer_mismatch']}")
        print(f"  summary_delta={q['summary_delta']} "
              f"distribution_mismatch={q['distribution_mismatch']} "
              f"identity_ok={q['identity_identity_ok']}")
        for group, entries in part["performance"]["groups"].items():
            limit = LIMITS[group]
            print(f"  group {group} (>= {limit['min_throughput']} win/s, "
                  f"<= {limit['max_rss_mib']} MiB):")
            for entry in entries:
                print(f"    bs={entry['batch_size']:>3} "
                      f"{entry['throughput']:8.1f} win/s "
                      f"rss={entry['peak_rss_mib']:6.1f} MiB "
                      f"pass={entry['pass']}")
        print(f"  any_group_pass={part['performance']['any_group_pass']}")
    print(f"ACCEPTANCE_OK={overall['acceptance_ok']}")
    sys.exit(0 if overall["acceptance_ok"] else 1)


if __name__ == "__main__":
    main()
