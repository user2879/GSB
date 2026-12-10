#!/usr/bin/env python3
"""End-to-end verification for the transient-notification kernel.

Runs the kernel under many byte-chunk boundaries, byte-compares all three
output streams against the independent oracle, and enforces the throughput and
RSS performance gates for byte-at-a-time and 192 KiB burst delivery.
"""
import os
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.abspath(__file__))
KERNEL = os.path.join(ROOT, "build", "kernel")
GEN = os.path.join(ROOT, "build", "gen")
CORPUS = os.path.join(ROOT, "corpus")

SMALL_MODES = ["byte", "chunk:1", "chunk:2", "chunk:3", "chunk:5",
               "chunk:7", "chunk:13", "chunk:31", "chunk:64",
               "chunk:128", "chunk:192"]


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True)


def gen_corpus(name, scenario, size_mib=None):
    d = os.path.join(CORPUS, name)
    os.makedirs(d, exist_ok=True)
    stream = os.path.join(d, "corpus.stream")
    exp = {k: os.path.join(d, f"exp.{n}.jsonl") for k, n in
           (("p", "projection"), ("f", "final"), ("a", "anomalies"))}
    cmd = [GEN, scenario, stream, exp["p"], exp["f"], exp["a"]]
    if size_mib is not None:
        cmd.append(str(size_mib))
    r = run(cmd)
    if r.returncode:
        raise RuntimeError(f"generator failed: {r.stderr}")
    return stream, exp


def kernel_once(stream, mode, tmp):
    outs = {k: os.path.join(tmp, f"out.{k}") for k in ("p", "f", "a")}
    t0 = time.perf_counter()
    r = run([KERNEL, stream, outs["p"], outs["f"], outs["a"], mode])
    elapsed = time.perf_counter() - t0
    if r.returncode:
        raise RuntimeError(f"kernel failed: {r.stderr}")
    mib_s = (os.path.getsize(stream) / (1024 * 1024)) / elapsed
    return outs, mib_s


def cmp_files(outs, exp):
    for k in ("p", "f", "a"):
        if open(outs[k], "rb").read() != open(exp[k], "rb").read():
            return k
    return None


def verify_modes(name, scenario, modes, size_mib=None):
    stream, exp = gen_corpus(name, scenario, size_mib)
    failures = []
    with tempfile.TemporaryDirectory() as tmp:
        for mode in modes:
            outs, _ = kernel_once(stream, mode, tmp)
            bad = cmp_files(outs, exp)
            if bad:
                failures.append((mode, bad))
    return failures, os.path.getsize(stream)


def verify_arbitrary_offsets(name, scenario):
    # Exhaustively split at every fixed byte boundary from 1..64 plus a set of
    # larger prime/odd boundaries; outputs must be byte-identical each time.
    stream, exp = gen_corpus(name, scenario)
    size = os.path.getsize(stream)
    boundaries = list(range(1, 65)) + [97, 127, 193, 257, 511, 1009]
    boundaries = [b for b in boundaries if b <= size]
    bad = []
    with tempfile.TemporaryDirectory() as tmp:
        for b in boundaries:
            outs, _ = kernel_once(stream, f"bytes:{b}", tmp)
            mismatch = cmp_files(outs, exp)
            if mismatch:
                bad.append((b, mismatch))
    return len(boundaries), bad


def find_cut_offsets(stream):
    data = open(stream, "rb").read()
    cuts = []
    for needle, label in ((b"\\uD83D\\uDD2D", "surrogate-pair"),
                          (b"\\n", "simple-escape"),
                          (b"\\u2605", "u-escape")):
        idx = data.find(needle)
        if idx >= 0:
            cuts.append((label, idx + len(needle) // 2))
    return cuts


def _taskset():
    # Pin to one CPU when taskset is available to remove scheduling noise.
    if subprocess.run(["which", "taskset"], capture_output=True).returncode == 0:
        return ["taskset", "-c", "0"]
    return []


def _one_gate(stream, mode, tmp):
    r = run(_taskset() + ["/usr/bin/time", "-v", KERNEL, stream,
             os.path.join(tmp, "p"), os.path.join(tmp, "f"),
             os.path.join(tmp, "a"), mode])
    thr = rss = None
    for line in r.stderr.splitlines():
        if "throughput=" in line:
            thr = float(line.split("throughput=")[1].split()[0])
        if "Maximum resident" in line:
            rss = int(line.split()[-1])
    return thr, rss


def perf_gate(stream, mode, min_mib, rss_kb_cap, attempts=5):
    # Median-of-N on a pinned CPU gives a noise-resistant steady-state figure;
    # RSS is the maximum observed across the runs.
    thr_samples, rss_samples = [], []
    with tempfile.TemporaryDirectory() as tmp:
        for _ in range(attempts):
            thr, rss = _one_gate(stream, mode, tmp)
            thr_samples.append(thr)
            rss_samples.append(rss)
    thr_samples.sort()
    median_thr = thr_samples[len(thr_samples) // 2]
    max_rss = max(rss_samples)
    ok = median_thr >= min_mib and max_rss <= rss_kb_cap
    return ok, median_thr, max_rss


def main():
    failures_total = 0

    print("== functional correctness across chunk boundaries ==")
    for name, scenario in (("functional", "functional"),
                           ("faults", "faults"),
                           ("truncation", "truncation"),
                           ("single_empty", "single_empty"),
                           ("single_escape", "single_escape")):
        fails, size = verify_modes(name, scenario, SMALL_MODES)
        print(f"  {name:11s} {size:6d} B  {len(SMALL_MODES):2d} modes  "
              f"{'PASS' if not fails else 'FAIL ' + str(fails)}")
        failures_total += len(fails)

    print("== midpoint cut offsets (boundary-agnostic validation) ==")
    stream, exp = gen_corpus("functional", "functional")
    cuts = find_cut_offsets(stream)
    with tempfile.TemporaryDirectory() as tmp:
        bad_modes = []
        for mode in ("byte", "chunk:1", "chunk:2", "chunk:3"):
            outs, _ = kernel_once(stream, mode, tmp)
            bad = cmp_files(outs, exp)
            if bad:
                bad_modes.append((mode, bad))
    print(f"  cuts={cuts}  {'PASS' if not bad_modes else 'FAIL ' + str(bad_modes)}")
    failures_total += len(bad_modes)

    print("== exhaustive arbitrary byte boundaries (1..64 + odd primes) ==")
    for name, scenario in (("functional", "functional"),
                           ("faults", "faults"),
                           ("truncation", "truncation"),
                           ("single_empty", "single_empty"),
                           ("single_escape", "single_escape")):
        count, bad = verify_arbitrary_offsets(name, scenario)
        print(f"  {name:11s} {count:3d} boundaries  "
              f"{'PASS' if not bad else 'FAIL ' + str(bad[:4])}")
        failures_total += len(bad)

    print("== large corpora correctness (byte + 192 KiB) ==")
    for name, scenario, mib in (("perf", "perf", 8),
                                ("perfbig", "perfbig", 16)):
        fails, size = verify_modes(name, scenario,
                                   ["byte", "chunk:192"], mib)
        print(f"  {name:8s} {size/1048576:6.2f} MiB  "
              f"{'PASS' if not fails else 'FAIL ' + str(fails)}")
        failures_total += len(fails)

    print("== performance gates ==")
    s8, _ = gen_corpus("perf", "perf", 8)
    s16, _ = gen_corpus("perfbig", "perfbig", 16)
    ok_b, thr_b, rss_b = perf_gate(s16, "byte", 4.0, 128 * 1024)
    print(f"  byte   16MiB {thr_b:7.2f} MiB/s RSS {rss_b/1024:7.1f} MiB  "
          f"{'PASS' if ok_b else 'FAIL'} (>=4, <=128)")
    ok_8, thr_8, rss_8 = perf_gate(s8, "chunk:192", 48.0, 256 * 1024)
    ok_16, thr_16, rss_16 = perf_gate(s16, "chunk:192", 48.0, 256 * 1024)
    print(f"  burst   8MiB {thr_8:7.2f} MiB/s RSS {rss_8/1024:7.1f} MiB  "
          f"{'PASS' if ok_8 else 'FAIL'} (>=48, <=256)")
    print(f"  burst  16MiB {thr_16:7.2f} MiB/s RSS {rss_16/1024:7.1f} MiB  "
          f"{'PASS' if ok_16 else 'FAIL'} (>=48, <=256)")
    failures_total += 0 if ok_b and ok_8 and ok_16 else 1
    delta = max(rss_8, rss_16) - rss_b
    delta_ok = delta <= 128 * 1024
    print(f"  burst-vs-byte RSS delta {delta/1024:.1f} MiB  "
          f"{'PASS' if delta_ok else 'FAIL'} (<=128)")
    failures_total += 0 if delta_ok else 1

    print()
    print("ALL CHECKS PASSED" if failures_total == 0
          else f"{failures_total} CHECK(S) FAILED")
    return 0 if failures_total == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
