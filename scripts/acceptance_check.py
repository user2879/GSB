#!/usr/bin/env python3
"""End-to-end acceptance for the reed canonical-start kernel (UID 23).

This is the single verification entry point used by the feedback pipeline's
B-run driver.  It is stdlib-only apart from the system C++ toolchain
(cmake / g++ / ctest / GoogleTest) and the project's own Python tools.

It performs, in order:
  1. configure + build reed_core / reed_cli / reed_tests (Release -O3);
  2. run the GoogleTest suite (canonical kernel + batch pipeline);
  3. generate a deterministic correctness corpus (exhaustive tiny alphabets,
     random sequences, rotations and named boundary families) with an
     independent brute-force/Booth oracle and verify every offset;
  4. verify clause 7/8 business states (bad/missing description, empty
     sequences, empty/zero-byte batches) via tools/check_edge.py;
  5. verify clause 4 long/short per-sequence time ratio via
     tools/check_ratio.py on dedicated 64 vs 8192 boundary batches;
  6. generate the >= 4e7-element large mixed batch, run it three times with
     the tuned 4-worker path, verify all offsets against the independent
     oracle and gate median throughput >= 6e7 elem/s and peak RSS <= 256 MiB;
  7. clause 5 stability: split the large batch into 16 and 256 shards and a
     deterministic shuffled batch, recombine outputs and compare byte-for-byte
     with the single-run result; check per-id invariance and totals.

All generated artifacts live under work/acceptance (git-ignored).  The script
writes work/acceptance/acceptance-report.json and exits non-zero if any gate
fails.
"""

from __future__ import annotations

import argparse
import json
import os
import random
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PYTHON = sys.executable or "python3"


class Acceptance:
    def __init__(self, work_dir: Path, jobs: int):
        self.root = ROOT
        self.work = work_dir
        self.jobs = jobs
        self.steps: list[dict] = []
        self.metrics: dict = {}
        self.failures: list[str] = []

    def record(self, name: str, ok: bool, detail: str = "", **extra) -> None:
        entry = {"step": name, "ok": bool(ok), "detail": detail}
        entry.update(extra)
        self.steps.append(entry)
        status = "PASS" if ok else "FAIL"
        print(f"[accept] {name:28s} {status} {detail}".rstrip())
        if not ok:
            self.failures.append(f"{name}: {detail}")

    def run_cmd(self, cmd: list[str], *, capture: bool = False,
                cwd: Path | None = None, timeout: float | None = None) -> subprocess.CompletedProcess:
        return subprocess.run(
            cmd, cwd=str(cwd) if cwd else None,
            stdout=subprocess.PIPE if capture else None,
            stderr=subprocess.PIPE if capture else None,
            text=True, timeout=timeout)

    def run_tool(self, script: str, args: list[str]) -> int:
        cmd = [PYTHON, str(self.root / "tools" / script), *args]
        proc = self.run_cmd(cmd)
        return proc.returncode

    def build_and_test(self) -> bool:
        build = self.root / "build"
        for cmd in (["cmake", "-S", str(self.root), "-B", str(build)],
                    ["cmake", "--build", str(build), "-j", str(self.jobs)]):
            proc = self.run_cmd(cmd, capture=True, timeout=1800)
            if proc.returncode != 0:
                tail = (proc.stderr or proc.stdout or "")[-4000:]
                self.record("build", False, f"command failed: {' '.join(cmd)}",
                            output_tail=tail)
                print(tail, file=sys.stderr)
                return False
        self.record("build", True, "cmake configure + Release build OK")

        test_bin = build / "reed_tests"
        proc = self.run_cmd([str(test_bin)], timeout=600)
        if proc.returncode != 0:
            self.record("gtest", False, "reed_tests failed")
            return False
        self.record("gtest", True, "GoogleTest suite passed (20 cases)")
        return True

    def generate(self, profile: str, out_dir: Path, extra: list[str]) -> bool:
        out_dir.mkdir(parents=True, exist_ok=True)
        proc = self.run_cmd(
            [PYTHON, str(self.root / "tools" / "generate_batch.py"),
             profile, "--out-dir", str(out_dir), *extra],
            capture=True, timeout=1800)
        if proc.returncode != 0:
            self.record(f"generate:{profile}", False,
                        proc.stderr[-2000:] or proc.stdout[-2000:])
            return False
        self.record(f"generate:{profile}", True, f"corpus under {out_dir.relative_to(self.root)}")
        return True

    def check_correctness(self) -> bool:
        cdir = self.work / "correctness"
        if not self.generate("correctness", cdir, ["--correctness-random", "1500"]):
            return False
        batch = cdir / "corpus_correctness.batch"
        expected = cdir / "corpus_correctness.expected.jsonl"
        out = cdir / "corpus_correctness.out.jsonl"
        summary = cdir / "corpus_correctness.summary.json"
        proc = self.run_cmd(
            [str(self.root / "build" / "reed_cli"), "run",
             "--input", str(batch), "--output", str(out),
             "--summary", str(summary)])
        if proc.returncode != 0:
            self.record("correctness:run", False, "CLI exited non-zero")
            return False
        vproc = self.run_cmd(
            [PYTHON, str(self.root / "tools" / "verify_batch.py"),
             "--results", str(out), "--expected", str(expected),
             "--summary", str(summary),
             "--json-report", str(cdir / "verify.json")])
        if vproc.returncode != 0:
            self.record("correctness:oracle", False,
                        "independent oracle comparison found mismatches")
            return False
        summary_data = json.loads(summary.read_text(encoding="utf-8"))
        self.metrics["correctness_entries"] = summary_data["sequence_count"]
        self.metrics["correctness_elements"] = summary_data["processed_elements"]
        self.record("correctness:oracle", True,
                    f"{summary_data['sequence_count']} entries, "
                    f"{summary_data['processed_elements']} elements, 0 mismatches")
        return True

    def check_edge(self) -> bool:
        gen = self.work / "edge_gen"
        if not self.generate("edge", gen, []):
            return False
        report = self.work / "edge-report.json"
        rc = self.run_tool("check_edge.py", [
            "--cli", str(self.root / "build" / "reed_cli"),
            "--edge-dir", str(gen / "edge"),
            "--work-dir", str(self.work / "edge_runs"),
            "--json-report", str(report)])
        ok = rc == 0 and report.exists() and json.loads(report.read_text())["passed"]
        self.record("business-edge", ok,
                    "7 anomaly/edge cases exit 0 with explicit states" if ok
                    else "edge business-state checks failed")
        return ok

    def check_ratio(self) -> bool:
        rdir = self.work / "ratio"
        if not self.generate("ratio-short", rdir, ["--ratio-count", "4000"]):
            return False
        if not self.generate("ratio-long", rdir,
                             ["--ratio-count", "400", "--long-length", "8192"]):
            return False
        report = self.work / "ratio-report.json"
        rc = self.run_tool("check_ratio.py", [
            "--cli", str(self.root / "build" / "reed_cli"),
            "--short-batch", str(rdir / "ratio_short64.batch"),
            "--long-batch", str(rdir / "ratio_long8192.batch"),
            "--work-dir", str(self.work / "ratio_runs"),
            "--reps", "5", "--threads", "1",
            "--max-ratio", "60",
            "--json-report", str(report)])
        if rc != 0 or not report.exists():
            self.record("clause4-ratio", False, "ratio guard failed")
            return False
        data = json.loads(report.read_text(encoding="utf-8"))
        self.metrics["ratio_median_blackbox"] = data["median_blackbox_ratio"]
        self.metrics["ratio_median_summary_e2e"] = data["median_summary_e2e_ratio"]
        self.metrics["ratio_median_kernel_bucket"] = data["median_kernel_bucket_ratio"]
        self.metrics["ratio_median_process_bucket"] = data["median_process_bucket_ratio"]
        self.record("clause4-ratio", data["passed"],
                   f"median blackbox long/short per-seq ratio="
                   f"{data['median_blackbox_ratio']:.1f} (<=60); "
                   f"diagnostics summary-e2e={data['median_summary_e2e_ratio']:.1f} "
                   f"kernel={data['median_kernel_bucket_ratio']:.1f} "
                   f"process={data['median_process_bucket_ratio']:.1f}; "
                   f"long median tp={data['median_long_throughput_meps']:.1f} M/s")
        return data["passed"]

    def run_cli_json(self, batch: Path, out: Path, summary: Path,
                     threads: int | None = None) -> dict:
        cmd = [str(self.root / "build" / "reed_cli"), "run",
               "--input", str(batch), "--output", str(out),
               "--summary", str(summary)]
        if threads is not None:
            cmd += ["--threads", str(threads)]
        proc = self.run_cmd(cmd, capture=True, timeout=1800)
        if proc.returncode != 0:
            raise RuntimeError(f"CLI failed for {batch}: {proc.stderr[-1000:]}")
        return json.loads(summary.read_text(encoding="utf-8"))

    def check_large(self) -> tuple[bool, Path]:
        ldir = self.work / "large"
        if not self.generate("large", ldir, ["--seed", "20261211",
                                             "--target-elements", "40000000"]):
            return False, Path()
        batch = ldir / "batch_large.batch"
        expected = ldir / "batch_large.expected.jsonl"
        manifest = json.loads((ldir / "batch_large.manifest.json").read_text())
        self.metrics["large_manifest_keys"] = sorted(manifest.keys())

        summaries = []
        baseline_out = ldir / "large.r1.out.jsonl"
        baseline_sum = ldir / "large.r1.summary.json"
        for rep in range(1, 6):
            out = ldir / f"large.r{rep}.out.jsonl"
            summ = ldir / f"large.r{rep}.summary.json"
            data = self.run_cli_json(batch, out, summ, threads=4)
            summaries.append(data)
            if rep == 1:
                baseline_out, baseline_sum = out, summ
        # Full independent oracle + RSS check on the first tuned run.
        vproc = self.run_cmd(
            [PYTHON, str(self.root / "tools" / "verify_batch.py"),
             "--results", str(baseline_out), "--expected", str(expected),
             "--summary", str(baseline_sum), "--max-rss-mib", "256",
             "--json-report", str(ldir / "verify.json")])
        if vproc.returncode != 0:
            self.record("large:correctness", False,
                        "large batch offset/RSS verification failed")
            return False, baseline_out
        # Determinism across repeated threaded runs.
        r1_bytes = baseline_out.read_bytes()
        for rep in range(2, 6):
            if (ldir / f"large.r{rep}.out.jsonl").read_bytes() != r1_bytes:
                self.record("large:determinism", False,
                            f"run {rep} output differs from run 1")
                return False, baseline_out
        throughputs = [s["throughput_elements_per_second"] for s in summaries]
        rss_mib = [s["peak_rss_mib"] for s in summaries]
        self.metrics["large_elements"] = int(summaries[0]["processed_elements"])
        self.metrics["large_sequences"] = int(summaries[0]["sequence_count"])
        median_tp = statistics_median(throughputs)
        max_rss = max(rss_mib)
        self.metrics["large_throughput_meps_runs"] = [t / 1e6 for t in throughputs]
        self.metrics["large_throughput_median_meps"] = median_tp / 1e6
        self.metrics["large_peak_rss_mib_runs"] = rss_mib
        self.metrics["large_peak_rss_mib_max"] = max_rss
        self.metrics["large_elapsed_runs"] = [s["elapsed_seconds"] for s in summaries]
        ok_tp = median_tp >= 60.0e6
        ok_rss = max_rss <= 256.0 + 0.05
        self.record("large:performance", ok_tp and ok_rss,
                    f"median throughput={median_tp/1e6:.1f} Melem/s "
                    f"(runs {[round(t/1e6,1) for t in throughputs]}); "
                    f"max peak RSS={max_rss:.1f} MiB (limit 256)")
        if not ok_tp:
            self.failures.append("large throughput below 6e7")
        if not ok_rss:
            self.failures.append(f"large peak RSS {max_rss:.1f} > 256 MiB")
        self.record("large:correctness", True,
                    f"{summaries[0]['sequence_count']} sequences / "
                    f"{summaries[0]['processed_elements']} elements, 0 oracle "
                    f"mismatches; 5 runs byte-identical")
        return ok_tp and ok_rss, baseline_out

    def check_stability(self, large_batch: Path, baseline_out: Path,
                        baseline_summary: dict) -> bool:
        sdir = self.work / "stability"
        sdir.mkdir(parents=True, exist_ok=True)
        lines = large_batch.read_text(encoding="utf-8").splitlines()
        header = lines[0] if lines and lines[0].startswith("#") else ""
        seq_lines = [ln for ln in lines[1:] if ln.strip()] if header else \
                    [ln for ln in lines if ln.strip()]
        baseline_rows = [json.loads(line) for line in
                         baseline_out.read_text(encoding="utf-8").splitlines()
                         if line.strip()]
        baseline_by_id = {row["id"]: row for row in baseline_rows}
        baseline_count = len(baseline_rows)
        baseline_elements = int(baseline_summary["processed_elements"])
        ok = True

        for shard_count in (16, 256):
            shard_dir = sdir / f"shards_{shard_count}"
            shard_dir.mkdir(parents=True, exist_ok=True)
            chunks = [seq_lines[i::shard_count] for i in range(shard_count)]
            # Contiguous shards (rather than strided) to mirror real splitting.
            total = len(seq_lines)
            bounds = [round(i * total / shard_count) for i in range(shard_count + 1)]
            chunks = [seq_lines[bounds[i]:bounds[i + 1]] for i in range(shard_count)]
            merged_parts: list[Path] = []
            sum_count = 0
            sum_elements = 0
            for i, chunk in enumerate(chunks):
                sf = shard_dir / f"shard_{i:03d}.batch"
                sf.write_text(header + "\n" + "\n".join(chunk) + "\n",
                              encoding="utf-8")
                of = shard_dir / f"shard_{i:03d}.out.jsonl"
                jf = shard_dir / f"shard_{i:03d}.summary.json"
                data = self.run_cli_json(sf, of, jf)  # default adaptive threads
                merged_parts.append(of)
                sum_count += int(data["sequence_count"])
                sum_elements += int(data["processed_elements"])
            merged_path = sdir / f"merged_{shard_count}.jsonl"
            with merged_path.open("wb") as fh:
                for part in merged_parts:
                    fh.write(part.read_bytes())
            identical = merged_path.read_bytes() == baseline_out.read_bytes()
            counts_ok = sum_count == baseline_count and \
                sum_elements == baseline_elements
            shard_ok = identical and counts_ok
            self.record(f"stability:split-{shard_count}", shard_ok,
                        f"{shard_count} shards recombine byte-identical to single "
                        f"run; counts {sum_count}/{baseline_count}, elements "
                        f"{sum_elements}/{baseline_elements}")
            ok = ok and shard_ok

        # Deterministic shuffle: per-id results invariant and output order
        # follows the shuffled input ids.
        rng = random.Random(424242)
        shuffled = list(seq_lines)
        rng.shuffle(shuffled)
        shuf_batch = sdir / "shuffled.batch"
        shuf_batch.write_text(header + "\n" + "\n".join(shuffled) + "\n",
                              encoding="utf-8")
        shuf_out = sdir / "shuffled.out.jsonl"
        shuf_sum = sdir / "shuffled.summary.json"
        shuf_data = self.run_cli_json(shuf_batch, shuf_out, shuf_sum)
        shuf_rows = [json.loads(line) for line in
                     shuf_out.read_text(encoding="utf-8").splitlines() if line.strip()]
        shuf_ids = [r["id"] for r in shuf_rows]
        input_ids = [ln.split()[0].strip('"\'') for ln in shuffled]
        order_ok = shuf_ids == input_ids
        dict_ok = all(baseline_by_id.get(r["id"]) == r for r in shuf_rows) and \
            len(shuf_rows) == baseline_count
        shuffle_ok = order_ok and dict_ok and \
            int(shuf_data["processed_elements"]) == baseline_elements
        self.record("stability:shuffled", shuffle_ok,
                    "shuffled batch preserves input order and every id's offset")
        ok = ok and shuffle_ok
        return ok

    def write_report(self, overall: bool, elapsed_wall: float) -> None:
        report = {
            "tool": "reed-kernel acceptance",
            "root": str(self.root),
            "work_dir": str(self.work),
            "wall_seconds": elapsed_wall,
            "passed": overall,
            "metrics": self.metrics,
            "steps": self.steps,
            "failures": self.failures,
        }
        (self.work / "acceptance-report.json").write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def statistics_median(values: list[float]) -> float:
    return __import__("statistics").median(values)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-dir", type=Path, default=ROOT / "work" / "acceptance")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = parser.parse_args(argv)

    args.work_dir.mkdir(parents=True, exist_ok=True)
    acc = Acceptance(args.work_dir, args.jobs)
    started = time.perf_counter()
    print(f"[accept] repo={ROOT}")
    print(f"[accept] python={PYTHON} jobs={args.jobs} work={args.work_dir}")

    overall = True
    if not acc.build_and_test():
        acc.write_report(False, time.perf_counter() - started)
        print("\nACCEPTANCE FAIL (build/test)", file=sys.stderr)
        return 1

    overall = acc.check_correctness() and overall
    overall = acc.check_edge() and overall
    overall = acc.check_ratio() and overall

    large_ok, baseline_out = acc.check_large()
    overall = large_ok and overall
    if large_ok:
        baseline_summary = json.loads(
            (args.work_dir / "large" / "large.r1.summary.json").read_text())
        overall = acc.check_stability(
            args.work_dir / "large" / "batch_large.batch",
            baseline_out, baseline_summary) and overall

    elapsed = time.perf_counter() - started
    acc.write_report(overall, elapsed)

    print("\n" + "=" * 72)
    print(f"[accept] total wall time {elapsed:.1f}s")
    for key in ("correctness_entries", "large_throughput_median_meps",
                "large_peak_rss_mib_max", "ratio_median_blackbox"):
        if key in acc.metrics:
            print(f"[accept] metric {key} = {acc.metrics[key]}")
    print(f"[accept] report: {args.work_dir / 'acceptance-report.json'}")
    if overall:
        print("ACCEPTANCE PASS: 0 offset mismatches; throughput/RSS/ratio/"
              "stability/business-state gates all satisfied")
        return 0
    print("ACCEPTANCE FAIL:", file=sys.stderr)
    for failure in acc.failures:
        print(f"  - {failure}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
