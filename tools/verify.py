#!/usr/bin/env python3
import argparse
import csv
import json
import math
import sys
from pathlib import Path


def fail(message):
    print(f"FAIL: {message}", file=sys.stderr)
    raise SystemExit(1)


def main():
    parser = argparse.ArgumentParser(description="Validate reef_diag output against the acceptance thresholds")
    parser.add_argument("data_dir")
    parser.add_argument("output_dir")
    parser.add_argument("--max-runtime", type=float, default=18.0)
    parser.add_argument("--max-rss", type=float, default=160.0)
    args = parser.parse_args()

    data = Path(args.data_dir)
    out = Path(args.output_dir)
    summary_path = out / "summary.json"
    if not summary_path.exists():
        fail(f"missing {summary_path}")
    summary = json.loads(summary_path.read_text(encoding="utf-8"))

    records = summary["records"]
    if records["included_fraction"] < 0.90 - 1e-12:
        fail(f"included record fraction {records['included_fraction']} < 0.90")
    if records["strict_included_fraction"] < 0.99 - 1e-12:
        fail(f"strict included record fraction {records['strict_included_fraction']} < 0.99")

    coverage = summary["coverage"]
    if coverage["out_of_bounds_transects"] != 0 or coverage["out_of_bounds_values"] != 0:
        fail(f"out-of-bounds coverage: {coverage}")
    if coverage["vanished_zero_area"] != 0:
        fail(f"zero-area transects vanished: {coverage['vanished_zero_area']}")

    decisions = summary["decisions"]
    if decisions["reusable_on_missing_or_single"] != 0:
        fail("missing or single-voyage transect was marked reusable")
    if decisions["reusable_on_directional"] != 0:
        fail("directional category change was marked reusable")

    range_audit = summary["range_invariance"]
    if range_audit["max_relative_difference"] > 0.005 + 1e-12:
        fail(f"whole/batch range difference {range_audit['max_relative_difference']} > 0.005")
    if range_audit["decision_differences"] != 0:
        fail(f"whole/batch decision differences {range_audit['decision_differences']} != 0")

    cov_ref = summary["coverage_reference_audit"]
    if cov_ref["available"]:
        if cov_ref["comparisons"] <= 0:
            fail("coverage reference was loaded but produced no comparisons")
        if cov_ref["max_relative_deviation"] > 0.02 + 1e-12:
            fail(f"coverage deviation {cov_ref['max_relative_deviation']} > 0.02")

    decision_ref = summary["decision_reference_audit"]
    if decision_ref["available"]:
        agreement = decision_ref.get("exact_agreement", 0.0)
        binary = decision_ref.get("binary_agreement", 0.0)
        if decision_ref.get("binary_considered", 0) and binary < 0.94 - 1e-12:
            fail(f"binary reusable agreement {binary} < 0.94")
        if decision_ref.get("exact_labeled", 0) and agreement < 0.94 - 1e-12:
            fail(f"exact decision agreement {agreement} < 0.94")
        denominator = decision_ref.get("false_unusable_denominator", 0)
        false_unusable = decision_ref.get("false_unusable_vs_supplement", 0)
        if denominator and false_unusable / denominator > 0.05 + 1e-12:
            fail("too many reference-supplement transects were marked unusable")

    three_case = summary["three_case_consistency"]
    if three_case["considered"] and three_case["matches"] / three_case["considered"] < 0.95 - 1e-12:
        fail("three-case reference agreement < 0.95")

    checks = summary["acceptance_checks"]
    for key, value in checks.items():
        if not value:
            fail(f"acceptance check failed: {key}")

    resources = summary["resources"]
    runtime = resources["elapsed_seconds"]
    rss = resources["peak_rss_mib"]
    if not ((runtime <= args.max_runtime and rss <= args.max_rss) or
            (runtime <= 30.0 and rss <= 96.0) or
            (runtime <= 18.0 and rss <= 160.0)):
        fail(f"resource limits not met: {runtime}s, {rss} MiB")

    transects = out / "transect_coverage.csv"
    with transects.open(newline="", encoding="utf-8") as handle:
        rows = list(csv.DictReader(handle))
    if not rows:
        fail("transect_coverage.csv has no transects")
    for row in rows:
        for category in ["live_coral", "algae", "bare_substrate", "sand", "other"]:
            value = float(row[f"{category}_ratio"])
            if math.isnan(value) or value < -1e-12 or value > 1.0 + 1e-12:
                fail(f"{row['transect_id']} {category} ratio out of bounds: {value}")

    for required in ["region_coverage.csv", "voyage_coverage.csv", "reusable_decisions.csv",
                     "supplement_plan.csv", "dispositions.csv", "report.md"]:
        if not (out / required).exists():
            fail(f"missing output {required}")

    print(f"PASS records={records['total']} included={records['included_fraction']:.4%} "
          f"coverage={cov_ref['max_relative_deviation']:.6f} decisions={decision_ref['exact_agreement']:.4f} "
          f"range={range_audit['max_relative_difference']:.8f} runtime={runtime:.3f}s rss={rss:.2f}MiB")


if __name__ == "__main__":
    main()
