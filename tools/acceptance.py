#!/usr/bin/env python3
"""End-to-end acceptance harness for the BLDBATCH banded batch solver.

This script is the executable specification of the task requirements:

  * builds the C++17/CMake project (unless --no-build);
  * generates the exact load profiles with tools/make_batch.cpp when the
    binary batch files are missing;
  * runs the solver on every edge scenario and independently verifies
    residuals / statuses / truth with tools/verify_batch.py (NumPy);
  * checks single-model batches, duplicate identities and the pathological
    near-singular classifications (requirement 7);
  * checks byte-identical solution files across thread counts (requirement 8);
  * benchmarks small4 / large4 / large7 with warm runs and evaluates the
    exact time/RSS tier predicates from requirements 3-6;
  * writes work/acceptance-result.json and exits non-zero on any failure.

The performance metric used for the tier decision is
``batch_report.json -> timing_ms.batch_pipeline`` (identical to the solver
stdout ``batch_ms``): the wall interval from batch scan start through the
close of the ordered solutions file, i.e. "batch data ready -> every
solution vector output".  Subprocess wall time is recorded alongside for
reference.  RSS is the per-process getrusage peak (``peak_rss_mib``).

Usage:
  python3 tools/acceptance.py [--threads 8] [--runs 5] [--warmup 1]
                              [--data-dir work/acceptance-data]
                              [--build-dir build] [--no-build] [--regen]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import statistics
import struct
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
TOOLS = REPO / "tools"

STATUS_NAME = {
    0: "SOLVED",
    1: "UNSTABLE_PIVOT",
    2: "SINGULAR",
    3: "UNSTABLE_RESIDUAL",
    4: "INVALID_MODEL",
}

EDGE_SCENARIOS = ["smoke", "single", "repeat", "pathological"]
PERF_PROFILES = [
    # key, generator scenario, file name, requirement label
    ("small4", "small4", "small4.blb", "R5 B4/500 n=400..2000"),
    ("large4", "large4", "large4.blb", "R3+R4 B4/2000 n=4000..9000"),
    ("large7", "large7", "large7.blb", "R6 B7/2000 n=4000..9000"),
]
ALL_SCENARIOS = EDGE_SCENARIOS + ["mixed"] + [p[1] for p in PERF_PROFILES]


class CheckFailure(RuntimeError):
    pass


def log(message: str) -> None:
    print(f"[accept] {message}", flush=True)


def run_command(argv, *, cwd=None, env=None, timeout=None):
    proc = subprocess.run(
    [str(a) for a in argv],
        cwd=str(cwd) if cwd else None,
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    return proc


def ensure_build(args) -> Path:
    build_dir = (REPO / args.build_dir).resolve()
    batch_bin = build_dir / "blade_batch"
    make_bin = build_dir / "blade_make_batch"
    tests_bin = build_dir / "blade_tests"
    if args.no_build and batch_bin.exists():
        return build_dir
    if not batch_bin.exists() or not make_bin.exists() or args.rebuild:
        log(f"configuring CMake in {build_dir}")
        cfg = run_command(
            ["cmake", "-S", REPO, "-B", build_dir,
             "-DCMAKE_BUILD_TYPE=Release"]
        )
        if cfg.returncode != 0:
            print(cfg.stdout)
            print(cfg.stderr, file=sys.stderr)
            raise CheckFailure("cmake configure failed")
        jobs = str(os.cpu_count() or 4)
        log(f"building with {jobs} jobs")
        bld = run_command(["cmake", "--build", build_dir, "-j", jobs])
        if bld.returncode != 0:
            print(bld.stdout[-4000:])
            print(bld.stderr[-4000:], file=sys.stderr)
            raise CheckFailure("cmake build failed")
    for binary in (batch_bin, make_bin, tests_bin):
        if not binary.exists():
            raise CheckFailure(f"expected build artifact missing: {binary}")
    return build_dir


def ensure_data(args, build_dir: Path) -> Path:
    data_dir = Path(args.data_dir)
    if not data_dir.is_absolute():
        data_dir = REPO / data_dir
    data_dir.mkdir(parents=True, exist_ok=True)
    maker = build_dir / "blade_make_batch"
    for scenario in ALL_SCENARIOS:
        batch_path = data_dir / f"{scenario}.blb"
        expected_path = data_dir / f"{scenario}.blb.expected.json"
        if args.regen or not batch_path.exists() or not expected_path.exists():
            log(f"generating scenario {scenario} -> {batch_path}")
            gen = run_command([maker, scenario, batch_path])
            if gen.returncode != 0 or not batch_path.exists():
                print(gen.stdout[-2000:])
                print(gen.stderr[-2000:], file=sys.stderr)
                raise CheckFailure(f"generator failed for {scenario}")
    return data_dir


def invoke_solver(batch_bin: Path, batch_path: Path, out_dir: Path,
                  threads: int) -> tuple[subprocess.CompletedProcess, dict, float]:
    out_dir.mkdir(parents=True, exist_ok=True)
    started = time.perf_counter()
    proc = run_command([
        batch_bin, batch_path, out_dir,
        "--threads", str(threads),
        "--report-name", "batch_report.json",
        "--solution-name", "solutions.bls",
        "--summary-name", "batch_summary.tsv",
    ])
    wall_ms = (time.perf_counter() - started) * 1000.0
    report_path = out_dir / "batch_report.json"
    report = json.loads(report_path.read_text(encoding="utf-8")) if report_path.exists() else {}
    return proc, report, wall_ms


def run_verifier(batch_path: Path, out_dir: Path, data_dir: Path,
                 scenario: str) -> dict:
    solutions = out_dir / "solutions.bls"
    report = out_dir / "batch_report.json"
    expected = data_dir / f"{scenario}.blb.expected.json"
    argv = [
        sys.executable, TOOLS / "verify_batch.py", batch_path,
        "--solutions", solutions,
        "--report", report,
        "--limit", "1e-10",
    ]
    if expected.exists():
        argv += ["--expected", expected]
    proc = run_command(argv, cwd=REPO, timeout=900)
    output = proc.stdout + proc.stderr
    max_res = None
    match = re.search(r"max_numpy_relative_residual=([0-9.eE+-]+)", output)
    if match:
        max_res = float(match.group(1))
    return {
        "returncode": proc.returncode,
        "ok": proc.returncode == 0 and "VERIFY_OK" in output,
        "max_numpy_residual": max_res,
        "tail": "\n".join(output.strip().splitlines()[-6:]),
    }


def read_solution_records(path: Path):
    """Minimal BLDSOL01 reader used for identity/order assertions."""
    data = path.read_bytes()
    if data[:8] != b"BLDSOL01":
        raise CheckFailure(f"bad solution magic in {path}")
    version, count = struct.unpack_from("<II", data, 8)
    if version != 1:
        raise CheckFailure(f"unsupported solution version {version}")
    offset = 16
    records = []
    for _ in range(count):
        index, id_len, n = struct.unpack_from("<III", data, offset)
        status = struct.unpack_from("<i", data, offset + 12)[0]
        residual = struct.unpack_from("<d", data, offset + 16)[0]
        offset += 24
        model_id = data[offset:offset + id_len].decode("utf-8", "replace")
        offset += id_len
        has_vector = status == 0
        vector_bytes = None
        if has_vector:
            vector_bytes = data[offset:offset + n * 8]
            offset += n * 8
        records.append({
            "index": index, "id": model_id, "n": n, "status": status,
            "residual": residual, "vector_bytes": vector_bytes,
        })
    if offset != len(data):
        raise CheckFailure(f"solution file trailing bytes: {len(data)-offset}")
    return records


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def evaluate_small4(t_ms_mean: float, rss_max_mib: float) -> dict:
    clauses = {
        "R5 t_mean<=120ms": t_ms_mean <= 120.0,
        "R5 peak_rss<=48MiB": rss_max_mib <= 48.0,
    }
    return {"requirement": "R5", "passed": all(clauses.values()), "clauses": clauses}


def evaluate_large4(t_ms_mean: float, rss_max_mib: float) -> dict:
    t = t_ms_mean
    r = rss_max_mib
    clauses = {
        "R3 primary: t<=400ms and rss<=96MiB": t <= 400.0 and r <= 96.0,
        "R3 mid band: 120<=t<=200ms and rss<=80MiB":
            120.0 <= t <= 200.0 and r <= 80.0,
        "R3 memory band: 48<=rss<=64MiB and t<=600ms":
            48.0 <= r <= 64.0 and t <= 600.0,
        "R4 fast boundary: t<=120ms and rss<=128MiB":
            t <= 120.0 and r <= 128.0,
        "R4 slow boundary: t>200ms and rss<=80MiB":
            t > 200.0 and r <= 80.0,
    }
    return {"requirement": "R3+R4", "passed": any(clauses.values()),
            "clauses": clauses}


def evaluate_large7(t_ms_mean: float, rss_max_mib: float) -> dict:
    t = t_ms_mean
    r = rss_max_mib
    clauses = {
        "R6 fast group: t<=500ms and rss<=160MiB":
            t <= 500.0 and r <= 160.0,
        "R6 memory group: t<=900ms and rss<=128MiB":
            t <= 900.0 and r <= 128.0,
    }
    return {"requirement": "R6", "passed": any(clauses.values()),
            "clauses": clauses}


def main() -> int:
    global REPO, TOOLS
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--repo", default=str(REPO))
    parser.add_argument("--build-dir", default="build")
    parser.add_argument("--data-dir", default="work/acceptance-data")
    parser.add_argument("--threads", type=int, default=8)
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--warmup", type=int, default=1)
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--rebuild", action="store_true")
    parser.add_argument("--regen", action="store_true")
    parser.add_argument("--skip-unit", action="store_true")
    parser.add_argument("--skip-determinism", action="store_true")
    parser.add_argument("--quick", action="store_true",
                        help="fewer benchmark runs for a fast smoke pass")
    args = parser.parse_args()

    REPO = Path(args.repo).resolve()
    TOOLS = REPO / "tools"
    if args.quick:
        args.runs = max(args.runs, 2)
        args.warmup = max(args.warmup, 1)

    work_dir = REPO / "work" / "acceptance-runs"
    shutil.rmtree(work_dir, ignore_errors=True)
    work_dir.mkdir(parents=True, exist_ok=True)

    result = {
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "host": platform.node(),
        "python": sys.version.split()[0],
        "cpu_count": os.cpu_count(),
        "threads": args.threads,
        "runs": args.runs,
        "warmup": args.warmup,
        "checks": [],
        "edge": {},
        "profiles": {},
        "determinism": {},
        "overall_pass": False,
    }
    failures = []

    def record_check(name: str, ok: bool, detail=""):
        result["checks"].append({"name": name, "ok": bool(ok), "detail": detail})
        stamp = "PASS" if ok else "FAIL"
        print(f"  [{stamp}] {name}" + (f" -- {detail}" if detail else ""), flush=True)
        if not ok:
            failures.append(name)

    try:
        build_dir = ensure_build(args)
        batch_bin = build_dir / "blade_batch"
        tests_bin = build_dir / "blade_tests"
        data_dir = ensure_data(args, build_dir)
        log(f"data directory: {data_dir}")

        # ---- Unit tests -------------------------------------------------
        if not args.skip_unit and tests_bin.exists():
            log("running unit tests")
            unit = run_command([tests_bin], timeout=300)
            unit_ok = unit.returncode == 0 and "UNIT_TESTS_OK" in (unit.stdout + unit.stderr)
            record_check("unit_tests", unit_ok,
                         "UNIT_TESTS_OK" if unit_ok else (unit.stderr[-300:]))

        # ---- Edge / status / identity requirements ----------------------
        log("edge scenarios: residuals, statuses, truth, identities")
        for scenario in EDGE_SCENARIOS:
            batch_path = data_dir / f"{scenario}.blb"
            out_dir = work_dir / f"edge_{scenario}"
            proc, report, wall_ms = invoke_solver(
                batch_bin, batch_path, out_dir, min(args.threads, 16))
            if proc.returncode != 0:
                record_check(f"edge:{scenario}:solver", False,
                             proc.stderr[-400:])
                continue
            verification = run_verifier(batch_path, out_dir, data_dir, scenario)
            record_check(f"edge:{scenario}:verify_residual_status_truth",
                         verification["ok"], verification["tail"].replace("\n", " | "))
            result["edge"][scenario] = {
                "report": report, "verification": verification,
                "wall_ms": wall_ms,
            }

            expected_path = data_dir / f"{scenario}.blb.expected.json"
            expected = json.loads(expected_path.read_text(encoding="utf-8"))
            report_models = {m["index"]: m for m in report.get("models", [])}
            mismatch = []
            for exp_model in expected["models"]:
                idx = exp_model["index"]
                rep_model = report_models.get(idx)
                if rep_model is None:
                    mismatch.append(f"index {idx} missing report")
                    continue
                expected_solved = exp_model.get("expect") == "solved"
                actual_solved = bool(rep_model.get("solvable"))
                if expected_solved != actual_solved:
                    mismatch.append(
                        f"index {idx} {exp_model['model_id']}: "
                        f"expected {'SOLVED' if expected_solved else 'unsolvable'} "
                        f"got {rep_model.get('status')}")
            record_check(f"edge:{scenario}:expected_statuses",
                         not mismatch, "; ".join(mismatch[:5]))

            records = read_solution_records(out_dir / "solutions.bls")
            order_ok = [r["index"] for r in records] == list(range(len(records)))
            record_check(f"edge:{scenario}:record_order", order_ok,
                         f"{len(records)} ordered records")

        # Requirement 7 explicit distributions / identities.
        path_rep = result["edge"]["pathological"]["report"]
        counts = path_rep.get("status_counts", {})
        path_ok = (counts.get("SOLVED") == 2 and counts.get("SINGULAR") == 4
                   and counts.get("UNSTABLE_PIVOT") == 1
                   and counts.get("UNSTABLE_RESIDUAL", 0) == 0
                   and counts.get("INVALID_MODEL", 0) == 0)
        record_check("R7:pathological distribution "
                     "{SOLVED:2,SINGULAR:4,UNSTABLE_PIVOT:1}", path_ok,
                     json.dumps(counts, ensure_ascii=False))

        single_records = read_solution_records(
            work_dir / "edge_single" / "solutions.bls")
        single_ok = (len(single_records) == 1
                     and single_records[0]["status"] == 0
                     and single_records[0]["n"] == 1200)
        record_check("R7:single-model batch emits exactly one solved record",
                     single_ok, json.dumps(
                         [{k: v for k, v in r.items() if k != "vector_bytes"}
                          for r in single_records], ensure_ascii=False))

        repeat_records = read_solution_records(
            work_dir / "edge_repeat" / "solutions.bls")
        repeat_ids = {r["id"] for r in repeat_records}
        repeat_ok = (len(repeat_records) == 4
                     and repeat_ids == {"REPEAT-BLADE-DUP"}
                     and all(r["status"] == 0 for r in repeat_records)
                     and [r["index"] for r in repeat_records] == [0, 1, 2, 3]
                     and all(r["vector_bytes"] is not None
                             and len(r["vector_bytes"]) == r["n"] * 8
                             for r in repeat_records))
        vectors_equal = len({hashlib.sha256(r["vector_bytes"]).hexdigest()
                             for r in repeat_records}) == 1
        record_check("R7:repeat models independent (4 records, same id, "
                     "ordered, each with vector)", repeat_ok,
                     f"ids={repeat_ids} vectors_byte_identical={vectors_equal}")

        # ---- Determinism across thread counts (requirement 8) -----------
        if not args.skip_determinism:
            log(f"determinism: large4 threads=1 vs threads={args.threads}")
            det_t1 = work_dir / "det_large4_t1"
            det_tn = work_dir / "det_large4_tN"
            p1, rep1, _ = invoke_solver(
                batch_bin, data_dir / "large4.blb", det_t1, 1)
            pn, repn, _ = invoke_solver(
                batch_bin, data_dir / "large4.blb", det_tn, args.threads)
            if p1.returncode == 0 and pn.returncode == 0:
                hash1 = sha256_file(det_t1 / "solutions.bls")
                hashn = sha256_file(det_tn / "solutions.bls")
                model_keys = ["status", "relative_residual", "node_count",
                              "half_width"]
                same_models = [
                    {k: m.get(k) for k in model_keys}
                    for m in rep1["models"]
                ] == [
                    {k: m.get(k) for k in model_keys}
                    for m in repn["models"]
                ]
                det_ok = hash1 == hashn and same_models
                result["determinism"] = {
                    "sha256_t1": hash1, "sha256_tN": hashn,
                    "solutions_byte_identical": hash1 == hashn,
                    "report_model_fields_identical": same_models,
                    "t1_batch_ms": rep1["timing_ms"]["batch_pipeline"],
                    f"t{args.threads}_batch_ms": repn["timing_ms"]["batch_pipeline"],
                }
                record_check(
                    f"R8:large4 solutions byte-identical t1 vs t{args.threads}",
                    det_ok, f"sha256={hash1[:16]}...")
            else:
                record_check("R8:determinism runs", False,
                             (p1.stderr or pn.stderr)[-300:])

        # ---- Performance tiers ------------------------------------------
        for key, scenario, filename, label in PERF_PROFILES:
            log(f"performance profile {key} ({label})")
            batch_path = data_dir / filename
            out_dir = work_dir / f"perf_{key}"
            batch_times = []
            wall_times = []
            rss_values = []
            last_report = {}
            for run_index in range(args.warmup + args.runs):
                proc, report, wall_ms = invoke_solver(
                    batch_bin, batch_path, out_dir, args.threads)
                if proc.returncode != 0:
                    record_check(f"perf:{key}:run{run_index}", False,
                                 proc.stderr[-400:])
                    break
                last_report = report
                if run_index >= args.warmup:
                    batch_times.append(report["timing_ms"]["batch_pipeline"])
                    wall_times.append(wall_ms)
                    rss_values.append(float(report["peak_rss_mib"]))
            if not batch_times:
                continue

            verification = run_verifier(batch_path, out_dir, data_dir, scenario)
            record_check(f"R2:{key}:numpy_residual<=1e-10",
                         verification["ok"],
                         f"max_numpy_residual={verification['max_numpy_residual']}")

            t_mean = statistics.mean(batch_times)
            t_median = statistics.median(batch_times)
            rss_max = max(rss_values)
            rss_median = statistics.median(rss_values)
            if key == "small4":
                tier = evaluate_small4(t_mean, rss_max)
            elif key == "large4":
                tier = evaluate_large4(t_mean, rss_max)
            else:
                tier = evaluate_large7(t_mean, rss_max)

            profile_result = {
                "label": label,
                "batch_ms": batch_times,
                "batch_mean_ms": t_mean,
                "batch_median_ms": t_median,
                "batch_min_ms": min(batch_times),
                "batch_max_ms": max(batch_times),
                "subprocess_wall_mean_ms": statistics.mean(wall_times),
                "rss_mib": rss_values,
                "rss_max_mib": rss_max,
                "rss_median_mib": rss_median,
                "status_counts": last_report.get("status_counts"),
                "solvable_count": last_report.get("solvable_count"),
                "verification": verification,
                "tier": tier,
            }
            result["profiles"][key] = profile_result

            log(f"  {key}: batch mean={t_mean:.1f}ms median={t_median:.1f} "
                f"range=[{min(batch_times):.1f},{max(batch_times):.1f}] "
                f"wall_mean={statistics.mean(wall_times):.1f}ms "
                f"rss_max={rss_max:.1f}MiB rss_med={rss_median:.1f}MiB")
            for clause, ok in tier["clauses"].items():
                print(f"    [{'PASS' if ok else '    '}] {clause}", flush=True)
            record_check(f"{tier['requirement']}:{key}:tier_predicate",
                         tier["passed"],
                         f"t_mean={t_mean:.1f}ms rss_max={rss_max:.1f}MiB")
            if not tier["passed"]:
                failures.append(f"tier:{key}")

        result["overall_pass"] = not failures
        json_out = REPO / "work" / "acceptance-result.json"
        json_out.parent.mkdir(parents=True, exist_ok=True)
        json_out.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n",
                            encoding="utf-8")
        log(f"machine-readable result: {json_out}")

        print("\n===== ACCEPTANCE SUMMARY =====")
        for check in result["checks"]:
            print(f"  [{'PASS' if check['ok'] else 'FAIL'}] {check['name']}")
        for key, profile in result["profiles"].items():
            tier = profile["tier"]
            print(f"  TIER {key:7s} {tier['requirement']:9s} "
                  f"{'PASS' if tier['passed'] else 'FAIL'} "
                  f"mean={profile['batch_mean_ms']:.1f}ms "
                  f"rss_max={profile['rss_max_mib']:.1f}MiB "
                  f"max_res={profile['verification']['max_numpy_residual']}")
        if result["determinism"]:
            d = result["determinism"]
            print(f"  DETERMINISM  {'PASS' if d.get('solutions_byte_identical') else 'FAIL'} "
                  f"(large4 t1 vs t{args.threads}, sha256 match)")
        if failures:
            print(f"\nACCEPTANCE_RESULT FAIL ({len(failures)} failed group(s): "
                  f"{', '.join(failures)})")
            return 1
        print("\nACCEPTANCE_RESULT PASS: all requirements 2-8 checks satisfied")
        return 0

    except CheckFailure as exc:
        result["overall_pass"] = False
        result["fatal_error"] = str(exc)
        json_out = REPO / "work" / "acceptance-result.json"
        json_out.parent.mkdir(parents=True, exist_ok=True)
        json_out.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n",
                            encoding="utf-8")
        print(f"\nACCEPTANCE_RESULT FAIL: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
