#!/usr/bin/env python3
"""Produce the review team's reference lists with one-window-at-a-time math.

Each window is classified through the same frozen model and the same
mask-aware feature function, but windows never share a batch, so the output
is the canonical per-window answer used by the acceptance verifier.
"""

import csv
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from spectral.corpus import StreamingCorpus
from spectral.features import classify
from spectral.frozen_model import N_CLASSES, load_model
from spectral.pipeline import SUMMARY_FIELDS


def build_reference(profile_dir, model_path):
    model = load_model(model_path)
    ref_dir = os.path.join(profile_dir, "reference")
    os.makedirs(ref_dir, exist_ok=True)

    window_path = os.path.join(ref_dir, "window_reference.csv")
    seen_identity = set()
    station = {}
    with StreamingCorpus(profile_dir) as corpus, \
            open(window_path, "w", newline="") as fh:
        fields = ("record_id", "station_id", "seq", "status",
                  "is_duplicate", "duplicate_of", "n_valid",
                  "ref_class", "ref_confidence", "unique_in_ledger")
        writer = csv.DictWriter(fh, fieldnames=fields)
        writer.writeheader()
        for index in range(len(corpus)):
            x, mask, rows = corpus.read_batch([index])
            row = rows[0]
            pred_class, confidence, _ = classify(x[0], mask[0], model)
            key = (int(row["station_id"]), int(row["seq"]))
            is_dup = int(row["is_duplicate"]) == 1
            unique = (not is_dup) and key not in seen_identity
            if unique:
                seen_identity.add(key)
            bucket = station.setdefault(int(row["station_id"]), {
                "valid": 0, "empty": 0, "single": 0, "dup": 0,
                "classes": [0] * N_CLASSES,
            })
            if is_dup:
                bucket["dup"] += 1
            elif row["status"] == "NORMAL":
                bucket["valid"] += 1
                bucket["classes"][pred_class] += 1
            elif row["status"] == "EMPTY":
                bucket["empty"] += 1
            elif row["status"] == "SINGLE":
                bucket["single"] += 1
            writer.writerow({
                "record_id": int(row["record_id"]),
                "station_id": int(row["station_id"]),
                "seq": int(row["seq"]),
                "status": row["status"],
                "is_duplicate": int(row["is_duplicate"]),
                "duplicate_of": row["duplicate_of"],
                "n_valid": int(row["n_valid"]),
                "ref_class": pred_class,
                "ref_confidence": repr(confidence),
                "unique_in_ledger": int(unique),
            })

    summary_path = os.path.join(ref_dir, "station_reference.csv")
    with open(summary_path, "w", newline="") as fh:
        writer = csv.DictWriter(fh, fieldnames=SUMMARY_FIELDS)
        writer.writeheader()
        for station_id in sorted(station):
            bucket = station[station_id]
            entry = {
                "station_id": station_id,
                "valid_window_count": bucket["valid"],
                "empty_window_count": bucket["empty"],
                "single_window_count": bucket["single"],
                "duplicate_record_count": bucket["dup"],
            }
            for k in range(N_CLASSES):
                entry[f"class_{k}_count"] = bucket["classes"][k]
            writer.writerow(entry)

    with open(os.path.join(ref_dir, "reference_meta.json"), "w") as fh:
        json.dump({
            "window_reference": os.path.basename(window_path),
            "station_reference": os.path.basename(summary_path),
            "valid_window_total": sum(b["valid"] for b in station.values()),
            "empty_total": sum(b["empty"] for b in station.values()),
            "single_total": sum(b["single"] for b in station.values()),
            "duplicate_total": sum(b["dup"] for b in station.values()),
            "unique_identities": len(seen_identity),
        }, fh, indent=2)
    print(f"reference written to {ref_dir}")


def main():
    model_path = os.path.join(ROOT, "data", "frozen_model.npz")
    for name in ("small", "large"):
        build_reference(os.path.join(ROOT, "data", name), model_path)


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if __name__ == "__main__":
    main()
