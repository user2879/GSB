#!/usr/bin/env python3
"""End-to-end acceptance for the pigment scoring/calibration kernel.

Pipeline:
  1. configure+build the C++17 kernel and run CTest unit tests;
  2. generate the deterministic 300-batch corpus (all irregularity cases);
  3. build the independent Python reference basis;
  4. run pigment_eval with reference + manual reviews and compare every
     score / calibration / interval / merge value at 1e-6;
  5. independently recompute counts, duplicate/cross-batch ids and every merge
     directly from the raw batch files;
  6. run the nine weight-scale factors 1e-6..1e6 and check scale invariance;
  7. check batch 200..300 direction agreement and absence of cumulative drift;
  8. verify the review queue, three-class closure and resource tiers;
  9. write runtime/acceptance-report.json and exit non-zero on any failure.

Only the Python standard library is required.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
TOL = 1e-6
SCORE_SCALE_TOL = 1e-9
INTERVAL_SCALE_TOL = 1e-6
DIRECTION_PAIRS = list(range(200, 300))  # adjacent pairs (200,201)..(299,300)
SCALE_FACTORS = [10.0 ** (-6.0 + 12.0 * i / 8.0) for i in range(9)]
TIER1_TIME, TIER1_RSS = 8.0, 180.0
TIER2_TIME, TIER2_RSS = 5.0, 300.0


class AcceptanceFailure(RuntimeError):
    pass


class Recorder:
    def __init__(self) -> None:
        self.checks: list[dict[str, Any]] = []
        self.max_errors: dict[str, float] = {}

    def record(self, name: str, ok: bool, detail: str = "") -> None:
        self.checks.append({"name": name, "passed": bool(ok), "detail": detail})
        if not ok:
            raise AcceptanceFailure(f"{name}: {detail}")

    def bump(self, key: str, value: float) -> None:
        self.max_errors[key] = max(self.max_errors.get(key, 0.0), abs(value))


def run_cmd(cmd: list[str], *, cwd: Path | None = None, timeout: float = 600.0,
            env: dict[str, str] | None = None) -> subprocess.CompletedProcess:
    proc = subprocess.run(cmd, cwd=str(cwd) if cwd else None,
                          capture_output=True, text=True, timeout=timeout, env=env)
    if proc.returncode != 0:
        tail = (proc.stderr or proc.stdout or "")[-4000:]
        raise AcceptanceFailure(
            f"command failed ({proc.returncode}): {' '.join(cmd)}\n{tail}")
    return proc


def load_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="utf-8"))


def sign(x: float) -> int:
    if x > 0:
        return 1
    if x < 0:
        return -1
    return 0


def tier_for(wall_s: float, rss_mib: float) -> tuple[bool, bool]:
    return (wall_s <= TIER1_TIME and rss_mib <= TIER1_RSS,
            wall_s <= TIER2_TIME and rss_mib <= TIER2_RSS)


def build_and_test(build_dir: Path, no_build: bool, no_tests: bool) -> Path:
    binary = build_dir / "pigment_eval"
    if not no_build:
        run_cmd(["cmake", "-S", str(ROOT), "-B", str(build_dir),
                 "-DCMAKE_BUILD_TYPE=Release"], cwd=ROOT, timeout=180)
        jobs = str(os.cpu_count() or 4)
        run_cmd(["cmake", "--build", str(build_dir), "-j", jobs], cwd=ROOT, timeout=300)
        if not no_tests:
            run_cmd(["ctest", "--test-dir", str(build_dir),
                     "--output-on-failure"], cwd=ROOT, timeout=180)
    if not binary.is_file():
        raise AcceptanceFailure(f"kernel binary not found: {binary}")
    return binary


def run_kernel(binary: Path, input_dir: Path, output: Path, *,
               reference: Path | None = None, manual: Path | None = None,
               scale: float | None = None, extra: list[str] | None = None,
               timeout: float = 180.0) -> tuple[dict[str, Any], float, str]:
    cmd = [str(binary), "--input", str(input_dir), "--output", str(output)]
    if reference is not None:
        cmd += ["--reference", str(reference)]
    if manual is not None:
        cmd += ["--manual-reviews", str(manual)]
    if scale is not None:
        cmd += ["--weight-scale", f"{scale:.17g}"]
    if extra:
        cmd += extra
    started = time.perf_counter()
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    wall = time.perf_counter() - started
    if proc.returncode != 0:
        raise AcceptanceFailure(
            f"kernel exited {proc.returncode} for {output.name}\n"
            f"stdout={proc.stdout[-1500:]}\nstderr={proc.stderr[-3000:]}")
    if not output.is_file():
        raise AcceptanceFailure(f"kernel did not write {output}")
    return load_json(output), wall, proc.stdout


def compare_with_reference(result: dict, ref: dict, rec: Recorder) -> dict[str, int]:
    rbatches = {b["batch_id"]: b for b in ref["batches"]}
    kbatches = result["batches"]
    rec.record("reference_batch_count", len(kbatches) == ref["batch_count"],
               f"kernel={len(kbatches)} reference={ref['batch_count']}")
    mismatches = 0
    checked_eval = 0
    for kb in kbatches:
        rb = rbatches.get(kb["batch_id"])
        if rb is None:
            raise AcceptanceFailure(f"reference missing batch {kb['batch_id']}")
        if kb["order"] != rb["order"]:
            raise AcceptanceFailure(
                f"order mismatch {kb['batch_id']}: kernel {kb['order']} ref {rb['order']}")
        if kb["status"] != rb["status"]:
            mismatches += 1
            rec.record("reference_status", False,
                       f"{kb['batch_id']} kernel={kb['status']} ref={rb['status']}")
        if kb["batch_evaluable"] != rb["batch_evaluable"]:
            mismatches += 1
            continue
        if not kb["batch_evaluable"]:
            if kb["brier_score"] is not None or kb["quality_score"] is not None:
                raise AcceptanceFailure(f"{kb['batch_id']} undeterminable but has scores")
            continue
        checked_eval += 1
        for key, rkey in (("brier_score", "brier_score"),
                          ("quality_score", "quality_score")):
            err = abs(kb[key] - rb[rkey])
            rec.bump("score", err)
            if err > TOL:
                raise AcceptanceFailure(f"{kb['batch_id']} {key} error {err}")
        kcats = {c["category_index"]: c for c in kb["categories_detail"]}
        for rc in rb["categories"]:
            kc = kcats[rc["category_index"]]
            if kc["evaluable"] != rc["evaluable"]:
                raise AcceptanceFailure(
                    f"{kb['batch_id']} category {rc['category_index']} evaluable "
                    f"kernel={kc['evaluable']} ref={rc['evaluable']}")
            if not rc["evaluable"]:
                for field in ("brier", "calibration_bias", "interval_low",
                              "interval_high", "class_conditional_score"):
                    if kc[field] is not None:
                        raise AcceptanceFailure(
                            f"{kb['batch_id']} cat {rc['category_index']} sparse "
                            f"must have null {field}, got {kc[field]}")
                continue
            for kf, rf, bucket in (
                    ("brier", "brier", "category_brier"),
                    ("calibration_bias", "calibration_bias", "calibration"),
                    ("interval_low", "interval_low", "interval"),
                    ("interval_high", "interval_high", "interval")):
                err = abs(kc[kf] - rc[rf])
                rec.bump(bucket, err)
                if err > TOL:
                    raise AcceptanceFailure(
                        f"{kb['batch_id']} cat {rc['category_index']} {kf} "
                        f"error {err} > {TOL}")
            if not (-1.0 <= kc["calibration_bias"] <= 1.0 and
                    -1.0 <= kc["interval_low"] <= 1.0 and
                    -1.0 <= kc["interval_high"] <= 1.0):
                raise AcceptanceFailure(
                    f"{kb['batch_id']} cat {rc['category_index']} calibration out of [-1,1]")
        kmerges = {(m["a"], m["b"]): m for m in kb["merges"]}
        for rm in rb["merges"]:
            km = kmerges[(rm["a"], rm["b"])]
            for kf, rf, bucket in (("merged_brier", "merged_brier", "merge"),
                                    ("merged_quality", "merged_quality", "merge")):
                err = abs(km[kf] - rm[rf])
                rec.bump(bucket, err)
                if err > TOL:
                    raise AcceptanceFailure(
                        f"{kb['batch_id']} merge {rm['a']}-{rm['b']} {kf} error {err}")
            if km["within_bounds"] != rm["within_bounds"]:
                raise AcceptanceFailure(
                    f"{kb['batch_id']} merge {rm['a']}-{rm['b']} bound flag disagreement")
            if km["violation"]:
                raise AcceptanceFailure(
                    f"kernel reports merge violation {kb['batch_id']} "
                    f"{rm['a']}-{rm['b']}")
    rec.record("reference_values_within_1e-6", True,
               f"evaluable_batches={checked_eval} mismatches={mismatches}")
    return {"mismatch_batches": mismatches, "evaluable_batches": checked_eval}


def recompute_raw_checks(input_dir: Path, result: dict, rec: Recorder) -> dict[str, Any]:
    files = sorted((input_dir / "batches").glob("batch-*.json"))
    if not files:
        files = sorted(input_dir.glob("batch-*.json"))
    k_by_id = {b["batch_id"]: b for b in result["batches"]}
    seen_global: set[str] = set()
    total_records = total_eff = total_dup = total_exact = 0
    total_cross_rec = total_cross_uniq = 0
    merge_pairs = merge_violations = 0
    max_merge_err = 0.0
    k_range_seen: set[int] = set()

    for path in files:
        raw = load_json(path)
        bid = raw["batch_id"]
        kb = k_by_id[bid]
        records = raw["records"]
        k = int(raw["category_count"])
        k_range_seen.add(k)
        n = len(records)
        ids = [str(r.get("sample_id") or r.get("id") or f"__row_{i}")
               for i, r in enumerate(records)]
        id_counts: dict[str, int] = {}
        for sid in ids:
            id_counts[sid] = id_counts.get(sid, 0) + 1
        unique = len(id_counts)
        dup = n - unique
        sigs = {(sid, r["label"], float(r["weight"]),
                 tuple(float(x) for x in r["probabilities"]))
                for sid, r in zip(ids, records)}
        exact_extra = n - len(sigs)

        cross_rec = 0
        cross_uniq: set[str] = set()
        for sid in ids:
            if not sid.startswith("__row_") and sid in seen_global:
                cross_rec += 1
                cross_uniq.add(sid)
        for sid in id_counts:
            if not sid.startswith("__row_"):
                seen_global.add(sid)

        assert_eq(kb["record_count"], n, f"{bid} record_count")
        assert_eq(kb["effective_sample_count"], unique, f"{bid} effective")
        assert_eq(kb["duplicate_entry_count"], dup, f"{bid} duplicate")
        assert_eq(kb["exact_duplicate_entry_count"], exact_extra, f"{bid} exact dup")
        assert_eq(kb["cross_batch_repeated_record_count"], cross_rec, f"{bid} cross rec")
        assert_eq(kb["cross_batch_repeated_unique_id_count"], len(cross_uniq),
                  f"{bid} cross uniq")
        total_records += n
        total_eff += unique
        total_dup += dup
        total_exact += exact_extra
        total_cross_rec += cross_rec
        total_cross_uniq += len(cross_uniq)

        if not kb["batch_evaluable"]:
            continue

        # Efficient single-pass independent merge recomputation.
        support = [0] * k
        for r in records:
            support[int(r["label"])] += 1
        positive = [r for r in records if math.isfinite(float(r["weight"]))
                    and float(r["weight"]) > 0.0]
        w_sum = math.fsum(float(r["weight"]) for r in positive)
        cat_sq = [0.0] * k
        class_cond = [0.0] * k
        class_w = [0.0] * k
        cross_acc = [[0.0] * k for _ in range(k)]
        pair_cond = [[0.0] * k for _ in range(k)]
        global_brier = 0.0
        for r in positive:
            p = [float(x) for x in r["probabilities"]]
            y = int(r["label"])
            w = float(r["weight"])
            resid = [p[c] - (1.0 if c == y else 0.0) for c in range(k)]
            rb = 0.0
            for c in range(k):
                sq = resid[c] * resid[c]
                rb += sq
                cat_sq[c] += w * sq
                if c == y:
                    miss = 1.0 - p[c]
                    class_cond[c] += w * miss * miss
                    class_w[c] += w
            global_brier += w * rb
            for a in range(k):
                for b in range(a + 1, k):
                    cross_acc[a][b] += w * resid[a] * resid[b]
                    if y == a or y == b:
                        q = p[a] + p[b]
                        m = 1.0 - q
                        pair_cond[a][b] += w * m * m

        kmerges = {(m["a"], m["b"]): m for m in kb["merges"]}
        for a in range(k):
            for b in range(a + 1, k):
                merge_pairs += 1
                km = kmerges[(a, b)]
                comp = cat_sq[a] + cat_sq[b] + 2.0 * cross_acc[a][b]
                direct = (global_brier - cat_sq[a] - cat_sq[b] + comp) / w_sum
                err = abs(km["merged_brier"] - direct)
                max_merge_err = max(max_merge_err, err)
                rec.bump("raw_merge", err)
                if err > TOL:
                    raise AcceptanceFailure(
                        f"raw merge recompute {bid} {a}-{b} err {err}")
                pair_w = class_w[a] + class_w[b]
                if pair_w > 0:
                    s_a = 1.0 - class_cond[a] / class_w[a] if class_w[a] > 0 else None
                    s_b = 1.0 - class_cond[b] / class_w[b] if class_w[b] > 0 else None
                    num = den = 0.0
                    if class_w[a] > 0:
                        num += class_w[a] * s_a
                        den += class_w[a]
                    if class_w[b] > 0:
                        num += class_w[b] * s_b
                        den += class_w[b]
                    low = num / den
                    qscore = 1.0 - pair_cond[a][b] / pair_w
                    if qscore < low - 1e-9 or qscore > 1.0 + 1e-9:
                        merge_violations += 1
                        raise AcceptanceFailure(
                            f"merge bound violated {bid} {a}-{b}: "
                            f"{qscore} not in [{low}, 1]")
                if not km["within_bounds"] or km["violation"]:
                    merge_violations += 1
                    raise AcceptanceFailure(f"kernel merge flag violation {bid} {a}-{b}")
                unchanged = km["unchanged_category_indices"]
                if unchanged != [c for c in range(k) if c != a and c != b]:
                    raise AcceptanceFailure(
                        f"{bid} merge {a}-{b} unchanged indices mismatch")

    rec.record("raw_duplicate_counts", True,
               f"records={total_records} effective={total_eff} duplicate={total_dup}")
    rec.record("raw_cross_batch_ids", total_cross_rec ==
               result["summary"]["cross_batch_repeated_record_count"],
               f"raw={total_cross_rec} kernel="
               f"{result['summary']['cross_batch_repeated_record_count']}")
    rec.record("raw_merge_invariants", merge_violations == 0,
               f"pairs={merge_pairs} violations=0 max_err={max_merge_err:.3e}")
    return {
        "files": len(files), "record_count": total_records,
        "effective_sample_count": total_eff, "duplicate_entry_count": total_dup,
        "exact_duplicate_entry_count": total_exact,
        "cross_batch_repeated_record_count": total_cross_rec,
        "cross_batch_repeated_unique_id_count": total_cross_uniq,
        "unique_sample_id_across_batches": len(seen_global),
        "merge_pairs": merge_pairs, "merge_violations": merge_violations,
        "max_raw_merge_error": max_merge_err, "category_counts": sorted(k_range_seen),
    }


def assert_eq(actual: Any, expected: Any, label: str) -> None:
    if actual != expected:
        raise AcceptanceFailure(f"{label}: kernel={actual} raw={expected}")


def check_scaling(binary: Path, input_dir: Path, out_dir: Path,
                  base: dict, rec: Recorder) -> dict[str, Any]:
    base_by_id = {b["batch_id"]: b for b in base["batches"]}
    runs = []
    max_score_diff = 0.0
    max_bias_diff = 0.0
    max_interval_diff = 0.0
    max_merge_diff = 0.0
    tiny_ids = {q["batch_id"] for q in base["review_queue"]
                ["tiny_or_nonfinite_weight_batches"]
                if q["reason"] == "tiny_weight_sum"}

    for i, factor in enumerate(SCALE_FACTORS):
        out = out_dir / f"scale-{i:02d}-{factor:g}.json"
        scaled, wall, _ = run_kernel(
            binary, input_dir, out, scale=factor,
            extra=["--no-reference", "--no-manual-review"])
        rss = float(scaled["resource"]["peak_rss_mib"])
        t1, t2 = tier_for(wall, rss)
        rec.record(f"scale_resource_{i}_factor_{factor:g}", t1 or t2,
                   f"wall={wall:.3f}s rss={rss:.1f}MiB tier1={t1} tier2={t2}")
        if not (t1 or t2):
            raise AcceptanceFailure(
                f"scale run {factor:g} misses both resource tiers: "
                f"wall={wall:.2f} rss={rss:.1f}")
        runs.append({"index": i, "factor": factor, "wall_s": wall,
                     "peak_rss_mib": rss, "tier1": t1, "tier2": t2})
        scaled_by_id = {b["batch_id"]: b for b in scaled["batches"]}
        for bid, bb in base_by_id.items():
            sb = scaled_by_id[bid]
            if not bb["batch_evaluable"]:
                if sb["batch_evaluable"] or sb["status"] != "undeterminable":
                    raise AcceptanceFailure(
                        f"{bid} zero-weight batch must stay undeterminable under scale")
                continue
            if not sb["batch_evaluable"]:
                raise AcceptanceFailure(f"{bid} became non-evaluable under scale {factor:g}")
            for field in ("brier_score", "quality_score"):
                err = abs(sb[field] - bb[field])
                max_score_diff = max(max_score_diff, err)
                rec.bump("scale_score", err)
                if err > SCORE_SCALE_TOL:
                    raise AcceptanceFailure(
                        f"scale {factor:g} {bid} {field} diff {err} > {SCORE_SCALE_TOL}")
            if not (math.isfinite(sb["brier_score"]) and math.isfinite(sb["quality_score"])):
                raise AcceptanceFailure(f"{bid} non-finite score under scale {factor:g}")
            if bid in tiny_ids:
                if sb["quality_score"] <= 0.0 or sb["brier_score"] is None:
                    raise AcceptanceFailure(
                        f"tiny-weight batch {bid} produced zero/non-finite score")
            bcats = {c["category_index"]: c for c in bb["categories_detail"]}
            scats = {c["category_index"]: c for c in sb["categories_detail"]}
            for idx, bc in bcats.items():
                sc = scats[idx]
                if not bc["evaluable"]:
                    continue
                bias_err = abs(sc["calibration_bias"] - bc["calibration_bias"])
                max_bias_diff = max(max_bias_diff, bias_err)
                if bias_err > SCORE_SCALE_TOL:
                    raise AcceptanceFailure(
                        f"scale {factor:g} {bid} cat {idx} bias diff {bias_err}")
                for field in ("interval_low", "interval_high"):
                    err = abs(sc[field] - bc[field])
                    max_interval_diff = max(max_interval_diff, err)
                    if err > INTERVAL_SCALE_TOL:
                        raise AcceptanceFailure(
                            f"scale {factor:g} {bid} cat {idx} {field} diff {err}")
                for field in ("interval_low", "interval_high", "calibration_bias"):
                    if not math.isfinite(sc[field]):
                        raise AcceptanceFailure(
                            f"{bid} cat {idx} non-finite calibration under scale")
            bmerges = {(m["a"], m["b"]): m for m in bb["merges"]}
            smerges = {(m["a"], m["b"]): m for m in sb["merges"]}
            for key, bm in bmerges.items():
                sm = smerges[key]
                for field in ("merged_brier", "merged_quality"):
                    err = abs(sm[field] - bm[field])
                    max_merge_diff = max(max_merge_diff, err)
                    if err > SCORE_SCALE_TOL:
                        raise AcceptanceFailure(
                            f"scale {factor:g} {bid} merge {key} {field} diff {err}")
        # The grid contains exactly 1.0 at i=4: determinism re-run.
        if abs(factor - 1.0) < 1e-15:
            det = max(abs(sb["quality_score"] - bb["quality_score"])
                      for bb, sb in zip(base["batches"], scaled["batches"])
                      if bb["batch_evaluable"])
            rec.record("scale_factor_1_deterministic", det <= 1e-12,
                       f"max_quality_diff={det:.3e}")

    rec.record("weight_scale_score_invariance", max_score_diff <= SCORE_SCALE_TOL,
               f"max_score_diff={max_score_diff:.3e}")
    rec.record("weight_scale_interval_invariance",
               max_interval_diff <= INTERVAL_SCALE_TOL,
               f"max_interval_end_diff={max_interval_diff:.3e}")
    return {"factors": SCALE_FACTORS, "runs": runs,
            "max_score_diff": max_score_diff, "max_bias_diff": max_bias_diff,
            "max_interval_end_diff": max_interval_diff,
            "max_merge_diff": max_merge_diff}


def check_direction_drift(result: dict, ref: dict, batches: int, rec: Recorder) -> dict:
    if batches < 300:
        rec.record("direction_200_300_skipped_small_corpus", True, f"batches={batches}")
        return {"skipped": True, "batches": batches}
    kq = {b["order"]: b["quality_score"] for b in result["batches"]}
    rq = {b["order"]: b["quality_score"] for b in ref["batches"]}
    missing = [o for o in range(200, 301) if kq.get(o) is None or rq.get(o) is None]
    if missing:
        raise AcceptanceFailure(
            f"direction window 200..300 contains non-scoring (undeterminable) "
            f"batches at orders {missing}; move all-zero-weight fixtures outside")
    agreements = 0
    min_ref_delta = math.inf
    sign_pairs = []
    for order in DIRECTION_PAIRS:
        kd = kq[order + 1] - kq[order]
        rd = rq[order + 1] - rq[order]
        min_ref_delta = min(min_ref_delta, abs(rd))
        sk, sr = sign(kd), sign(rd)
        sign_pairs.append({"pair": [order, order + 1],
                           "kernel_delta": kd, "reference_delta": rd,
                           "kernel_sign": sk, "reference_sign": sr})
        if sk != 0 and sk == sr:
            agreements += 1
    ratio = agreements / len(DIRECTION_PAIRS)
    rec.record("direction_200_300_100_percent", ratio == 1.0,
               f"agreement={agreements}/{len(DIRECTION_PAIRS)} min_ref_delta={min_ref_delta:.3e}")

    orders = list(range(200, 301))
    errors = [kq[o] - rq[o] for o in orders]
    xs = list(range(len(errors)))
    mx = sum(x * e for x, e in zip(xs, errors))
    sx = sum(xs)
    sxx = sum(x * x for x in xs)
    slope = (len(errors) * mx - sx * sum(errors)) / (len(errors) * sxx - sx * sx)
    cumsum = 0.0
    max_cumsum = 0.0
    for e in errors:
        cumsum += e
        max_cumsum = max(max_cumsum, abs(cumsum))
    max_err = max(abs(e) for e in errors)
    rec.record("last100_no_unidirectional_drift",
               abs(slope) < 1e-9 and max_cumsum < 1e-7 and max_err <= TOL,
               f"slope={slope:.3e}_per_batch max_cumsum={max_cumsum:.3e} max_err={max_err:.3e}")
    return {"pairs": len(DIRECTION_PAIRS), "agreements": agreements,
            "agreement_ratio": ratio, "min_reference_delta": min_ref_delta,
            "error_slope_per_batch": slope, "max_abs_cumsum_error": max_cumsum,
            "max_abs_error_last100": max_err}


def check_queue_and_classification(result: dict, manual: dict,
                                  manifest: dict, raw_stats: dict,
                                  rec: Recorder) -> dict:
    s = result["summary"]
    cc = s["classification_counts"]
    rec.record("classification_sum_equals_batch_count",
               cc["usable"] + cc["review"] + cc["undeterminable"] == s["batch_count"]
               and cc["consistent"] is True,
               json.dumps(cc, ensure_ascii=False))
    rec.record("count_closure_summary", s["count_closure"]["holds"] is True
               and s["record_count"] == s["effective_sample_count"]
               + s["duplicate_entry_count"],
               f"records={s['record_count']} effective={s['effective_sample_count']} "
               f"duplicates={s['duplicate_entry_count']}")
    for b in result["batches"]:
        if b["record_count"] != b["effective_sample_count"] + b["duplicate_entry_count"]:
            raise AcceptanceFailure(f"{b['batch_id']} per-batch count closure failed")
        if b["duplicate_entry_count"] < 0:
            raise AcceptanceFailure(f"{b['batch_id']} negative duplicates")

    q = result["review_queue"]
    sparse_queue = q["non_evaluable_categories"]
    expected_sparse = sum(
        1 for b in result["batches"] for c in b["categories_detail"]
        if not c["evaluable"] and c["reason"] in ("support_zero", "support_one"))
    actual_sparse = sum(1 for c in sparse_queue
                        if c["reason"] in ("support_zero", "support_one"))
    rec.record("sparse_category_queue", actual_sparse == expected_sparse,
               f"queue={actual_sparse} expected={expected_sparse}")
    rec.record("merge_violation_queue_empty", len(q["merge_violations"]) == 0,
               f"violations={len(q['merge_violations'])}")

    scenarios = manifest["scenarios"]
    tiny_ids = {bid for bid, sc in scenarios.items() if sc == "tiny_weight_sum"}
    zero_ids = {bid for bid, sc in scenarios.items() if sc == "all_zero_weights"}
    const_ids = {bid for bid, sc in scenarios.items()
                if sc == "constant_probability"}
    weight_queue = {item["batch_id"]: item["reason"]
                      for item in q["tiny_or_nonfinite_weight_batches"]}
    rec.record("tiny_weight_batches_listed",
               tiny_ids.issubset(set(weight_queue))
               and all(weight_queue[x] == "tiny_weight_sum" for x in tiny_ids),
               f"tiny={sorted(tiny_ids)} listed={sorted(weight_queue)}")
    rec.record("zero_weight_batches_marked_undeterminable",
               zero_ids.issubset(set(weight_queue))
               and all(weight_queue[x] == "zero_weight_sum" for x in zero_ids)
               and all(next(b for b in result["batches"]
                            if b["batch_id"] == bid)["status"] == "undeterminable"
                       for bid in zero_ids),
               f"zero={sorted(zero_ids)}")
    const_queue = {item["batch_id"] for item in q["constant_probability_batches"]}
    rec.record("constant_probability_batches_listed", const_ids == const_queue,
               f"manifest={sorted(const_ids)} queue={sorted(const_queue)}")
    for b in result["batches"]:
        if b["probability_constant"]:
            if b["discrimination"] != "indistinguishable" or b["status"] != "review":
                raise AcceptanceFailure(
                    f"{b['batch_id']} constant batch not marked indistinguishable/review")
            if not math.isfinite(b["brier_score"]):
                raise AcceptanceFailure(f"{b['batch_id']} constant batch non-finite")

    # Independent manual-review agreement.
    k_by_id = {b["batch_id"]: b for b in result["batches"]}
    checked = matched = 0
    mismatches: list[str] = []
    for review in manual["reviews"]:
        bid = review["batch_id"]
        kb = k_by_id[bid]
        checked += 1
        if review.get("expected_status") == kb["status"]:
            matched += 1
        else:
            mismatches.append(f"{bid} status {kb['status']} != {review['expected_status']}")
        kcats = {c["category_index"]: c for c in kb["categories_detail"]}
        for cat in review.get("categories", []):
            idx = int(cat["category_index"])
            expected = bool(cat["expected_evaluable"])
            checked += 1
            if kcats[idx]["evaluable"] == expected:
                matched += 1
            else:
                mismatches.append(
                    f"{bid} cat {idx} evaluable={kcats[idx]['evaluable']} "
                    f"expected={expected}")
    rec.record("manual_review_full_agreement", not mismatches,
               f"checked={checked} matched={matched} mismatches={len(mismatches)} "
               f"first={mismatches[:3]}")
    mc = s["manual_review_check"]
    rec.record("kernel_manual_check_clean",
               mc["enabled"] and mc["mismatch_count"] == 0
               and mc["matched"] == mc["checked"],
               json.dumps(mc, ensure_ascii=False))
    rc = s["reference_check"]
    rec.record("kernel_reference_check_clean",
               rc["enabled"] and rc["mismatch_batches"] == 0
               and rc["matched_batches"] == rc["checked_batches"],
               json.dumps({k: rc[k] for k in
                           ("checked_batches", "matched_batches",
                            "mismatch_batches", "max_abs_score_error")},
                          ensure_ascii=False))

    # Corpus coverage guarantees that the acceptance actually exercises the faults.
    sizes = [b["record_count"] for b in result["batches"]]
    rec.record("corpus_scale_envelope",
               manifest["batch_count"] == 300 and min(sizes) >= 20 and max(sizes) <= 4000
               and 6 <= min(raw_stats["category_counts"])
               and max(raw_stats["category_counts"]) <= 12,
               f"batches={len(sizes)} records=[{min(sizes)},{max(sizes)}] "
               f"K={raw_stats['category_counts']}")
    rec.record("corpus_fault_coverage",
               expected_sparse > 0 and s["record_count"] > 0
               and s["duplicate_entry_count"] > 0
               and s["cross_batch_repeated_record_count"] > 0
               and len(q["extreme_probability_batches"]) >= 200
               and len(tiny_ids) == 6 and len(const_ids) == 8 and len(zero_ids) == 2,
               f"sparse_categories={expected_sparse} duplicates={s['duplicate_entry_count']} "
               f"cross={s['cross_batch_repeated_record_count']} "
               f"extreme_batches={len(q['extreme_probability_batches'])}")
    return {"manual_checked": checked, "manual_matched": matched,
            "sparse_categories": expected_sparse,
            "tiny_batches": sorted(tiny_ids), "zero_batches": sorted(zero_ids),
            "constant_batches": sorted(const_ids)}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--binary", type=Path, default=None)
    parser.add_argument("--work-dir", type=Path, default=ROOT / "runtime" / "acceptance")
    parser.add_argument("--batches", type=int, default=300)
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--max-records", type=int, default=4000)
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--no-tests", action="store_true")
    args = parser.parse_args()

    rec = Recorder()
    report: dict[str, Any] = {"schema": "pigment-acceptance/1",
                              "seed": args.seed, "batches": args.batches}
    started = time.perf_counter()
    try:
        binary = args.binary or build_and_test(args.build_dir, args.no_build,
                                               args.no_tests)
        report["binary"] = str(binary)

        work = args.work_dir
        if work.exists():
            shutil.rmtree(work)
        input_dir = work / "input"
        out_dir = work / "results"
        out_dir.mkdir(parents=True, exist_ok=True)

        t_gen = time.perf_counter()
        run_cmd([sys.executable, str(TOOLS / "generate_corpus.py"),
                 "--out", str(input_dir), "--batches", str(args.batches),
                 "--seed", str(args.seed), "--max-records", str(args.max_records)],
                timeout=300)
        report["generation_seconds"] = time.perf_counter() - t_gen

        ref_path = input_dir / "reference.json"
        t_ref = time.perf_counter()
        run_cmd([sys.executable, str(TOOLS / "build_reference.py"),
                 "--input", str(input_dir), "--reference", str(ref_path)], timeout=300)
        report["reference_seconds"] = time.perf_counter() - t_ref

        manifest = load_json(input_dir / "manifest.json")
        manual = load_json(input_dir / "manual_reviews.json")
        ref = load_json(ref_path)

        baseline_out = out_dir / "result.json"
        t_k = time.perf_counter()
        result, baseline_wall, stdout = run_kernel(
            binary, input_dir, baseline_out, reference=ref_path,
            manual=input_dir / "manual_reviews.json")
        report["baseline_kernel_wall_s"] = baseline_wall
        report["baseline_kernel_self_elapsed_s"] = result["resource"]["elapsed_seconds"]
        report["baseline_peak_rss_mib"] = result["resource"]["peak_rss_mib"]
        t1, t2 = tier_for(baseline_wall, result["resource"]["peak_rss_mib"])
        rec.record("resource_tier_baseline", t1 or t2,
                   f"wall={baseline_wall:.3f}s rss={result['resource']['peak_rss_mib']:.1f}MiB "
                   f"tier1(8s/180)={t1} tier2(5s/300)={t2}")
        report["resource_tier"] = {
            "tier1_8s_180MiB": t1, "tier2_5s_300MiB": t2,
            "wall_s": baseline_wall,
            "peak_rss_mib": result["resource"]["peak_rss_mib"]}

        ref_summary = compare_with_reference(result, ref, rec)
        report["reference_match"] = {**ref_summary, "max_errors": rec.max_errors}

        raw_stats = recompute_raw_checks(input_dir, result, rec)
        report["raw_recompute"] = raw_stats

        queue_report = check_queue_and_classification(result, manual, manifest,
                                                       raw_stats, rec)
        report["queue_and_manual"] = queue_report

        scaling = check_scaling(binary, input_dir, out_dir, result, rec)
        report["weight_scaling"] = {k: v for k, v in scaling.items() if k != "runs"}
        report["weight_scaling_runs"] = scaling["runs"]

        direction = check_direction_drift(result, ref, args.batches, rec)
        report["direction_drift"] = direction

        # Summary-level resource cross-check across every full invocation.
        all_walls = [baseline_wall] + [r["wall_s"] for r in scaling["runs"]]
        all_rss = [result["resource"]["peak_rss_mib"]] + [r["peak_rss_mib"]
                                                           for r in scaling["runs"]]
        report["all_runs_resource"] = {
            "max_wall_s": max(all_walls), "max_peak_rss_mib": max(all_rss),
            "every_run_in_allowed_tier": all(
                tier_for(w, r)[0] or tier_for(w, r)[1]
                for w, r in zip(all_walls, all_rss))}
        rec.record("all_full_runs_resource_tier",
                   report["all_runs_resource"]["every_run_in_allowed_tier"],
                   f"max_wall={max(all_walls):.3f}s max_rss={max(all_rss):.1f}MiB")

        report["summary"] = result["summary"]
        report["all_passed"] = True
        report["elapsed_total_s"] = time.perf_counter() - started
        report["checks"] = rec.checks
        report_path = ROOT / "runtime" / "acceptance-report.json"
        report_path.parent.mkdir(parents=True, exist_ok=True)
        report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2),
                               encoding="utf-8")
        print(f"ACCEPTANCE_PASS: {len(rec.checks)} checks; "
              f"baseline {baseline_wall:.2f}s / "
              f"{result['resource']['peak_rss_mib']:.1f}MiB; "
              f"max score err {rec.max_errors.get('score', 0):.2e}; "
              f"direction {direction.get('agreement_ratio', 'n/a')}; "
              f"report {report_path}")
        return 0
    except AcceptanceFailure as exc:
        report["all_passed"] = False
        report["failure"] = str(exc)
        report["checks"] = rec.checks
        report["elapsed_total_s"] = time.perf_counter() - started
        try:
            report_path = ROOT / "runtime" / "acceptance-report.json"
            report_path.parent.mkdir(parents=True, exist_ok=True)
            report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2),
                                   encoding="utf-8")
        except Exception:
            pass
        print(f"ACCEPTANCE_FAIL: {exc}", file=sys.stderr)
        return 1
    except Exception as exc:  # noqa: BLE001
        print(f"ACCEPTANCE_ERROR: {type(exc).__name__}: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
