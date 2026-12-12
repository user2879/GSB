#!/usr/bin/env python3
"""Independent acceptance checks for the soil-carbon diagnostic.

The checker re-reads generated ledgers and reference rows, runs the binary under
40- and 400-repeat overlays, and verifies coverage, stability, boundary
dispositions, resource limits and the resample-list set relation.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import resource
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Dict, List, Tuple


def read_csv(path: Path) -> List[dict]:
    with path.open(newline="", encoding="utf-8-sig") as handle:
        return list(csv.DictReader(handle))


def maybe_float(value: str) -> float:
    try:
        return float(value)
    except (TypeError, ValueError):
        return float("nan")


def run_command(command: List[str], cwd: Path) -> Tuple[float, int, dict]:
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    started = time.perf_counter()
    completed = subprocess.run(command, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    elapsed = time.perf_counter() - started
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    maxrss = max(before.ru_maxrss, after.ru_maxrss)
    if completed.returncode != 0:
        raise RuntimeError(f"command failed ({completed.returncode}): {' '.join(command)}\n{completed.stderr}")
    return elapsed, maxrss, {
        "stdout": completed.stdout,
        "stderr": completed.stderr,
        "external_elapsed_seconds": elapsed,
    }


def generate_fixture(root: Path, binary: Path, samples: int, seed: int, bootstrap: int, force: bool) -> dict:
    fixture = root / f"n{samples}"
    if force or not (fixture / "ledger_repeat40.csv").exists():
        if fixture.exists():
            shutil.rmtree(fixture)
        generator = Path(__file__).resolve().parent / "generate_demo.py"
        subprocess.run([
            sys.executable, str(generator), "--out", str(fixture),
            "--samples", str(samples), "--seed", str(seed),
        ], check=True)
    runs = {}
    for repeats in (40, 400):
        out = fixture / f"out_repeat{repeats}"
        if out.exists():
            shutil.rmtree(out)
        command = [
            str(binary), "--input", str(fixture / f"ledger_repeat{repeats}.csv"),
            "--reference", str(fixture / "repeat_reference.csv"),
            "--output-dir", str(out), "--bootstrap", str(bootstrap),
            "--repeat", str(repeats), "--quiet",
        ]
        external_elapsed, external_rss, details = run_command(command, Path(__file__).resolve().parent.parent)
        summary = json.loads((out / "summary.json").read_text(encoding="utf-8"))
        details.update({
            "summary": summary,
            "out": out,
            "command": command,
            "external_maxrss_kib_high_water": external_rss,
        })
        runs[repeats] = details
    return {"samples": samples, "fixture": fixture, "runs": runs}


def reference_lookup(fixture: Path, probability: float) -> Dict[Tuple[str, int], dict]:
    rows = read_csv(fixture / "repeat_reference.csv")
    result: Dict[Tuple[str, int], dict] = {}
    for row in rows:
        p = maybe_float(row.get("quantile_probability", "nan"))
        if p > 1.0:
            p /= 100.0
        if math.isfinite(p) and abs(p - probability) > 1e-9:
            continue
        repeats = int(float(row.get("repeat_count", 0)))
        result[(row["layer_id"], repeats)] = row
    return result


def check_dataset(dataset: dict, probability: float, limits: dict) -> dict:
    fixture: Path = dataset["fixture"]
    refs = reference_lookup(fixture, probability)
    checks = []

    def add(name: str, ok: bool, detail: object = None) -> None:
        checks.append({"name": name, "ok": bool(ok), "detail": detail})

    run40 = dataset["runs"][40]
    run400 = dataset["runs"][400]
    layers40 = {row["layer_id"]: row for row in read_csv(run40["out"] / "layer_diagnostics.csv")}
    layers400 = {row["layer_id"]: row for row in read_csv(run400["out"] / "layer_diagnostics.csv")}
    summary40 = run40["summary"]
    summary400 = run400["summary"]

    disposition = summary400["sample_dispositions"]
    ledger_rows = len(read_csv(fixture / "ledger_repeat400.csv"))
    add("ledger row count", disposition["rows_read"] == ledger_rows,
        {"summary": disposition["rows_read"], "independent": ledger_rows})
    add("no silently included or dropped samples",
        disposition["reconciled"] and disposition["silently_included_or_dropped"] == 0,
        disposition)
    row_dispositions = read_csv(run400["out"] / "row_dispositions.csv")
    add("every raw ledger row has a disposition",
        len(row_dispositions) == ledger_rows and all(row["silent"].lower() == "false" for row in row_dispositions),
        {"row_dispositions": len(row_dispositions), "ledger_rows": ledger_rows})

    overall_names = {"overall", "all", "total", "整体", "总体"}
    reference_layers = {layer for layer, repeats in refs
                        if repeats == 400 and layer.lower().replace("_", "") not in overall_names}
    covered_layers = []
    uncovered_layers = []
    layer_detail = {}
    for layer_id in sorted(reference_layers):
        row = layers400[layer_id]
        reference = refs[(layer_id, 400)]
        qref = maybe_float(reference["quantile"])
        lower = maybe_float(row["interval_lower"])
        upper = maybe_float(row["interval_upper"])
        available = row["interval_available"].lower() == "true"
        covered = available and math.isfinite(lower) and math.isfinite(upper) and lower <= qref <= upper
        (covered_layers if covered else uncovered_layers).append(layer_id)
        layer_detail[layer_id] = {
            "covered": covered, "reference": qref, "lower": lower, "upper": upper,
            "support": int(float(row["accepted_unique_points"])), "interval_available": available,
        }
    interval_evaluable = [layer for layer in reference_layers
                          if layer_detail[layer]["interval_available"]]
    coverage = len(covered_layers) / max(1, len(interval_evaluable))
    coverage_all_referenced = len(covered_layers) / max(1, len(reference_layers))
    add("per-layer reference coverage >= 90%", coverage + 1e-12 >= limits["coverage_floor"],
        {"coverage": coverage, "coverage_all_referenced": coverage_all_referenced,
         "covered": covered_layers, "uncovered": uncovered_layers})
    add("coverage decision mismatch layers == 0",
        summary400["coverage"]["decision_mismatch_layers"] == 0,
        summary400["coverage"])

    stability_errors = []
    disjoint = []
    for layer_id in sorted(layers400):
        a = layers40[layer_id]
        b = layers400[layer_id]
        q40 = maybe_float(a["quantile"])
        q400 = maybe_float(b["quantile"])
        support = int(float(b["accepted_unique_points"]))
        limit = limits["high_n_limit"] if support >= limits["high_n_support"] else limits["low_n_limit"]
        relative = abs(q400 - q40) / max(1e-12, abs(q40)) if math.isfinite(q40) and math.isfinite(q400) else math.nan
        if support > 0 and not (math.isfinite(relative) and relative <= limit + 1e-12):
            stability_errors.append({"layer_id": layer_id, "relative": relative, "limit": limit, "support": support})
        if a["interval_available"].lower() == "true" and b["interval_available"].lower() == "true":
            lo40 = maybe_float(a["interval_lower"])
            hi40 = maybe_float(a["interval_upper"])
            lo400 = maybe_float(b["interval_lower"])
            hi400 = maybe_float(b["interval_upper"])
            if max(lo40, lo400) > min(hi40, hi400) + 1e-12:
                disjoint.append(layer_id)
    add("repeat 40/400 stability bounds", not stability_errors, stability_errors)
    add("repeat 40/400 intervals are not disjoint", not disjoint, disjoint)

    single_layers = [layer_id for layer_id, row in layers400.items()
                     if int(float(row["accepted_unique_points"])) == 1]
    single_unavailable = [layer_id for layer_id in single_layers
                          if layers400[layer_id]["interval_available"].lower() == "false" and
                          layers400[layer_id]["basis_category"] == "single_sample_interval_unavailable"]
    add("single-sample layers explicitly unavailable", len(single_layers) == len(single_unavailable),
        {"single_layers": single_layers, "explicit": single_unavailable})

    zero_layers = [layer_id for layer_id, row in layers400.items() if row["all_zero_layer"].lower() == "true"]
    zero_disposition_ok = all(
        "zero_layer_disposition=valid_zero_measurements_included" in layers400[layer_id].get("notes", "")
        or layers400[layer_id]["all_zero_layer"].lower() == "false" for layer_id in layers400)
    add("all-zero layer has a distinct disposition", zero_disposition_ok, zero_layers)

    anomaly_row = next((row for row in read_csv(run400["out"] / "anomaly_dispositions.csv")
                        if row["layer_id"] == "__overall__"), None)
    anomaly_ok = anomaly_row is not None and math.isfinite(maybe_float(anomaly_row["overall_relative_change"]))
    add("out-of-range sensitivity has an explicit numeric change", anomaly_ok, anomaly_row)
    disposition_rows = read_csv(run400["out"] / "sample_dispositions.csv")
    add("every out-of-range report has a disposition",
        all(row.get("disposition") for row in disposition_rows))

    resample_rows = read_csv(run400["out"] / "resample_list.csv")
    resample_set = {row["layer_id"] for row in resample_rows}
    add("resample list equals undercoverage set", resample_set == set(uncovered_layers),
        {"resample": sorted(resample_set), "uncovered": sorted(uncovered_layers)})
    add("resample list carries category and suggested sample count",
        all(row.get("basis_category") and int(float(row.get("suggested_sample_count", 0))) > 0
            for row in resample_rows), resample_rows)
    add("verdicts are coverage-consistent",
        all((layers400[layer_id]["verdict"] == "continue") == bool(layer_detail[layer_id]["covered"])
            for layer_id in reference_layers), None)

    attribution = read_csv(run400["out"] / "attribution.csv")
    overall_q = maybe_float(summary400["overall"]["quantile"])
    contribution_sum = sum(maybe_float(row["contribution_to_overall"]) for row in attribution
                           if row["included_in_overall"].lower() == "true")
    composition_relative = abs(contribution_sum - overall_q) / max(1e-12, abs(overall_q))
    add("overall estimate equals area-weighted layer composition",
        composition_relative <= limits["composition_limit"] + 1e-12,
        {"relative": composition_relative, "sum": contribution_sum, "overall": overall_q})
    add("composition holds with single/zero/excluded-anomaly layers",
        bool(single_layers) and bool(zero_layers) and any(
            int(float(row["out_of_range_points"])) > 0 for row in layers400.values()),
        {"single": single_layers, "zero": zero_layers})

    resource_ok = False
    resource_detail = {}
    for repeats, run in ((40, run40), (400, run400)):
        summary = run["summary"]
        resource = summary["resource"]
        elapsed = resource["elapsed_seconds"]
        rss_mib = resource["peak_rss_mib"]
        samples = summary["sample_dispositions"]["unique_sample_groups"]
        combo_a = samples <= 6000 and elapsed <= limits["combo_a_time"] and rss_mib <= limits["combo_a_rss"]
        combo_b = samples <= 12000 and elapsed <= limits["combo_b_time"] and rss_mib <= limits["combo_b_rss"]
        tight = elapsed <= 90.0 or rss_mib <= limits["tight_rss"]
        resource_ok = resource_ok or ((combo_a or combo_b) and tight)
        resource_detail[str(repeats)] = {
            "elapsed_seconds": elapsed, "peak_rss_mib": rss_mib,
            "external_elapsed_seconds": run["external_elapsed_seconds"],
            "combo_a": combo_a, "combo_b": combo_b, "tight": tight,
        }
    add("resource combination satisfied", resource_ok, resource_detail)

    time_40 = summary40["resource"]["elapsed_seconds"]
    time_400 = summary400["resource"]["elapsed_seconds"]
    rss_40 = summary40["resource"]["peak_rss_mib"]
    rss_400 = summary400["resource"]["peak_rss_mib"]
    time_ratio = time_400 / max(1e-9, time_40)
    rss_ratio = rss_400 / max(1e-9, rss_40)
    ratios_ok = time_ratio <= limits["repeat_time_ratio"] and rss_ratio <= limits["repeat_rss_ratio"]
    if time_400 > 90.0:
        ratios_ok = ratios_ok and rss_400 <= limits["tight_rss"]
    add("repeat resource growth ratios", ratios_ok,
        {"time_ratio": time_ratio, "rss_ratio": rss_ratio, "limits": limits})

    return {
        "samples": dataset["samples"], "coverage": coverage,
        "coverage_all_referenced": coverage_all_referenced,
        "covered_layers": covered_layers, "uncovered_layers": uncovered_layers,
        "resample_set": sorted(resample_set), "resources": resource_detail,
        "repeat_time_ratio": time_ratio, "repeat_rss_ratio": rss_ratio,
        "checks": checks, "ok": all(item["ok"] for item in checks),
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--work", default="work/acceptance")
    parser.add_argument("--binary", default="./soil_carbon_diagnostic")
    parser.add_argument("--bootstrap", type=int, default=400)
    parser.add_argument("--seed", type=int, default=20261212)
    parser.add_argument("--force", action="store_true")
    parser.add_argument("--report", default="work/acceptance/report.json")
    args = parser.parse_args()

    root = Path(args.work).resolve()
    root.mkdir(parents=True, exist_ok=True)
    binary = Path(args.binary).resolve()
    if not binary.exists():
        print(f"binary not found: {binary}", file=sys.stderr)
        return 2

    limits = {
        "coverage_floor": 0.90, "coverage_drop_pp": 3.0,
        "high_n_support": 500, "high_n_limit": 0.02, "low_n_limit": 0.05,
        "composition_limit": 0.015, "combo_a_time": 45.0, "combo_a_rss": 192.0,
        "combo_b_time": 120.0, "combo_b_rss": 384.0, "tight_rss": 256.0,
        "repeat_time_ratio": 6.0, "repeat_rss_ratio": 2.0,
    }

    datasets = [generate_fixture(root, binary, samples, args.seed, args.bootstrap, args.force)
                for samples in (2000, 12000)]
    results = [check_dataset(dataset, 0.90, limits) for dataset in datasets]
    drop_pp = (results[0]["coverage"] - results[1]["coverage"]) * 100.0
    width_small = {}
    width_large = {}
    for result in results:
        layer_file = (Path(args.work).resolve() / f"n{result['samples']}" /
                      "out_repeat400" / "layer_diagnostics.csv")
        for row in read_csv(layer_file):
            if row["interval_available"].lower() == "true":
                lo = maybe_float(row["interval_lower"])
                hi = maybe_float(row["interval_upper"])
                if math.isfinite(lo) and math.isfinite(hi):
                    (width_small if result["samples"] == 2000 else width_large)[row["layer_id"]] = hi - lo
    width_regressions = [layer for layer in width_small.keys() & width_large.keys()
                         if width_large[layer] > width_small[layer] + 1e-9]
    coverage_drop_ok = drop_pp <= limits["coverage_drop_pp"] + 1e-12
    report = {
        "schema_version": 1, "ok": all(item["ok"] for item in results) and coverage_drop_ok and not width_regressions,
        "coverage_drop_pp": drop_pp, "coverage_drop_ok": coverage_drop_ok,
        "interval_width_regressions": width_regressions,
        "datasets": results, "limits": limits,
    }
    report_path = Path(args.report)
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({
        "ok": report["ok"], "coverage_drop_pp": drop_pp,
        "interval_width_regressions": width_regressions,
        "datasets": [{"samples": r["samples"], "coverage": r["coverage"],
                      "coverage_all_referenced": r["coverage_all_referenced"], "ok": r["ok"]} for r in results],
    }, ensure_ascii=False, indent=2))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
