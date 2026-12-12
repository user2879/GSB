"""End-to-end batched inference, anomaly isolation, dedup and station ledger."""

import csv
import json
import os
import resource
import time

import numpy as np

from .corpus import StreamingCorpus
from .features import infer_batch
from .frozen_model import N_CLASSES, load_model

WINDOW_FIELDS = (
    "record_id",
    "station_id",
    "seq",
    "status",
    "is_duplicate",
    "duplicate_of",
    "n_bands",
    "n_valid",
    "label",
    "pred_class",
    "confidence",
    "unique_in_ledger",
)
SUMMARY_FIELDS = (
    "station_id",
    "valid_window_count",
    "empty_window_count",
    "single_window_count",
    "duplicate_record_count",
    *[f"class_{k}_count" for k in range(N_CLASSES)],
)


def _peak_rss_mib():
    usage = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    # Linux reports kilobytes; macOS reports bytes.
    if usage > 1 << 26:
        return usage / (1024.0 ** 2)
    return usage / 1024.0


def run_pipeline(profile_dir, model_path, batch_size, out_dir,
                 measure_memory=True):
    os.makedirs(out_dir, exist_ok=True)
    model = load_model(model_path)
    start = time.perf_counter()
    results = []

    with StreamingCorpus(profile_dir) as corpus:
        n_records = len(corpus)
        for x, mask, rows in corpus.iter_batches(batch_size):
            classes, confidence, _ = infer_batch(x, mask, model)
            for slot, row in enumerate(rows):
                results.append((row, int(classes[slot]),
                                float(confidence[slot])))

    # One (station, seq) identity is kept once. The corpus marks
    # retransmissions explicitly, so a retransmission arriving before its
    # donor is still excluded; only the original record enters station counts.
    seen_identity = set()
    window_rows = []
    station = {}
    for row, pred_class, confidence in results:
        key = (int(row["station_id"]), int(row["seq"]))
        is_dup = int(row["is_duplicate"]) == 1
        unique = (not is_dup) and key not in seen_identity
        if unique:
            seen_identity.add(key)
        bucket = station.setdefault(int(row["station_id"]), {
            "valid": 0,
            "empty": 0,
            "single": 0,
            "dup": 0,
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

        window_rows.append({
            "record_id": int(row["record_id"]),
            "station_id": int(row["station_id"]),
            "seq": int(row["seq"]),
            "status": row["status"],
            "is_duplicate": int(row["is_duplicate"]),
            "duplicate_of": row["duplicate_of"],
            "n_bands": int(row["n_bands"]),
            "n_valid": int(row["n_valid"]),
            "label": int(row["label"]),
            "pred_class": pred_class,
            "confidence": repr(confidence),
            "unique_in_ledger": int(unique),
        })

    window_rows.sort(key=lambda item: item["record_id"])
    window_path = os.path.join(out_dir, "window_results.csv")
    with open(window_path, "w", newline="") as fh:
        writer = csv.DictWriter(fh, fieldnames=WINDOW_FIELDS)
        writer.writeheader()
        writer.writerows(window_rows)

    summary_rows = []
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
        summary_rows.append(entry)
    summary_path = os.path.join(out_dir, "station_summary.csv")
    with open(summary_path, "w", newline="") as fh:
        writer = csv.DictWriter(fh, fieldnames=SUMMARY_FIELDS)
        writer.writeheader()
        writer.writerows(summary_rows)

    elapsed = time.perf_counter() - start
    report = {
        "batch_size": batch_size,
        "n_records": n_records,
        "elapsed_seconds": elapsed,
        "throughput_windows_per_second": n_records / elapsed,
        "peak_rss_mib": _peak_rss_mib() if measure_memory else None,
        "window_results": os.path.relpath(window_path, os.path.dirname(out_dir)),
        "station_summary": os.path.relpath(summary_path, os.path.dirname(out_dir)),
        "valid_window_total": sum(b["valid"] for b in station.values()),
        "empty_total": sum(b["empty"] for b in station.values()),
        "single_total": sum(b["single"] for b in station.values()),
        "duplicate_total": sum(b["dup"] for b in station.values()),
    }
    report_path = os.path.join(out_dir, "run_report.json")
    with open(report_path, "w") as fh:
        json.dump(report, fh, indent=2)
    return report

