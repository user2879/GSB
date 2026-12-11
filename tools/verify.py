#!/usr/bin/env python3
"""End-to-end acceptance checks for the delivery rotation kernel.

The harness generates deterministic streams, splits the same bytes at several
independent rotation boundaries, runs the C++ kernel in byte and 1 MiB feed
modes, and compares every delivery/error/pending position with generator truth.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Any, Iterable


ROOT = Path(__file__).resolve().parent.parent
KERNEL = ROOT / "build" / "delivery-kernel"
GEN = ROOT / "tools" / "gen_corpus.py"
MIB = 1024 * 1024
RSS_192M_KIB = 192 * 1024
MAX_SECONDS_192M = 35.0


class CheckFailure(RuntimeError):
    pass


def check(cond: bool, message: str) -> None:
    if not cond:
        raise CheckFailure(message)


def read_jsonl(path: Path) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    if not path.exists():
        return rows
    with path.open("r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                rows.append(json.loads(line))
    return rows


def canonical_hash(value: Any) -> str:
    raw = json.dumps(value, ensure_ascii=False, sort_keys=True,
                     separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(raw).hexdigest()


def load_manifest(corpus: Path) -> dict[str, Any]:
    return json.loads((corpus / "manifest.json").read_text(encoding="utf-8"))


def locate(manifest: dict[str, Any], logical: int, *, after: bool = False) -> tuple[str, int]:
    files = manifest["files"]
    total = manifest["total_bytes"]
    if logical < 0:
        logical = 0
    if logical > total:
        logical = total
    target = logical - 1 if after and logical > 0 else logical
    for item in files:
        start = item["start"]
        end = start + item["size"]
        if start <= target < end:
            off = target - start + (1 if after and logical > 0 else 0)
            return item["name"], off
    if files:
        last = files[-1]
        return last["name"], last["size"] if logical == total else 0
    return "", logical


def hash_stream_slice(stream: Path, start: int, length: int) -> str:
    h = hashlib.sha256()
    with stream.open("rb") as f:
        f.seek(start)
        left = length
        while left:
            chunk = f.read(min(left, MIB))
            if not chunk:
                raise CheckFailure("truth slice extends past canonical stream")
            h.update(chunk)
            left -= len(chunk)
    return h.hexdigest()


def contains_replacement(value: Any) -> bool:
    if isinstance(value, str):
        return "\ufffd" in value
    if isinstance(value, dict):
        return any(contains_replacement(k) or contains_replacement(v)
                   for k, v in value.items())
    if isinstance(value, list):
        return any(contains_replacement(v) for v in value)
    return False


def verify_deliveries(corpus: Path, out: Path,
                      full_entry_check: bool = True,
                      require_raw: bool = True) -> list[dict[str, Any]]:
    truth = read_jsonl(corpus / "truth.jsonl")
    actual = read_jsonl(out / "deliveries.jsonl")
    manifest = load_manifest(corpus)
    stream = corpus / "stream.sdr"
    check(len(actual) == len(truth),
          f"delivery count mismatch in {out}: {len(actual)} != {len(truth)}")
    canonical: list[dict[str, Any]] = []
    for i, (got, exp) in enumerate(zip(actual, truth)):
        where = f"delivery #{i} {exp.get('delivery_id')}"
        check(got.get("delivery_id") == exp["delivery_id"],
              f"{where}: id mismatch")
        check(got.get("end_status") == exp["end_status"],
              f"{where}: end status mismatch")
        for key in ("start_logical", "end_logical", "end_complete_logical"):
            check(got.get(key) == exp[key], f"{where}: {key} mismatch")
        sf, so = locate(manifest, exp["start_logical"])
        ef, eo = locate(manifest, exp["end_logical"])
        cf, co = locate(manifest, exp["end_complete_logical"], after=True)
        check(got.get("start_file") == sf and got.get("start_offset") == so,
              f"{where}: start file/offset mismatch")
        check(got.get("end_file") == ef and got.get("end_offset") == eo,
              f"{where}: end file/offset mismatch")
        check(got.get("end_complete_file") == cf and got.get("end_complete_offset") == co,
              f"{where}: end-complete file/offset mismatch")
        check(got.get("record_bytes") == exp["raw_length"],
              f"{where}: raw length mismatch")
        if "params" in exp:
            check(got.get("params") == exp["params"], f"{where}: params mismatch")
        else:
            check(canonical_hash(got.get("params")) == exp["params_sha256"],
                  f"{where}: params hash mismatch")
        statuses = [
            {"source": s.get("source"), "state": s.get("state"),
             "message": s.get("message")}
            for s in got.get("statuses", [])
        ]
        check(statuses == exp["statuses"], f"{where}: status messages mismatch")
        check(len(got.get("param_entries", [])) == exp["entry_count"],
              f"{where}: parameter entry count mismatch")
        check(not contains_replacement(got.get("params")),
              f"{where}: replacement character in decoded parameters")
        if "raw_record" in got:
            raw = got["raw_record"].encode("utf-8")
            check(len(raw) == exp["raw_length"], f"{where}: raw_record length mismatch")
            check(hashlib.sha256(raw).hexdigest() == exp["raw_sha256"],
                  f"{where}: raw_record hash mismatch")
            check(hash_stream_slice(stream, exp["start_logical"],
                                    exp["raw_length"]) == exp["raw_sha256"],
                  f"{where}: raw bytes do not match canonical stream")
        elif require_raw:
            check(exp["raw_length"] == 0, f"{where}: raw_record missing")
        if full_entry_check:
            for entry in got.get("param_entries", []):
                check("\ufffd" not in entry.get("key", "") and
                      "\ufffd" not in entry.get("value", "") and
                      "\ufffd" not in entry.get("key_literal", "") and
                      "\ufffd" not in entry.get("value_literal", ""),
                      f"{where}: replacement character in parameter literal")
        canonical.append({
            "delivery_id": exp["delivery_id"],
            "end_status": exp["end_status"],
            "start_logical": exp["start_logical"],
            "end_logical": exp["end_logical"],
            "end_complete_logical": exp["end_complete_logical"],
            "raw_sha256": exp["raw_sha256"],
            "params_sha256": exp.get("params_sha256", canonical_hash(exp.get("params"))),
            "statuses": exp["statuses"],
            "entry_count": exp["entry_count"],
        })
    return canonical


def verify_errors(corpus: Path, out: Path) -> list[dict[str, Any]]:
    expected_path = corpus / "errors_expected.jsonl"
    expected = read_jsonl(expected_path)
    actual = read_jsonl(out / "errors.jsonl")
    if not expected_path.exists():
        check(not actual, f"unexpected errors in {out}")
        return []
    check(len(actual) == len(expected),
          f"error count mismatch in {out}: {len(actual)} != {len(expected)}")
    canonical: list[dict[str, Any]] = []
    for i, (got, exp) in enumerate(zip(actual, expected)):
        check(got.get("category") == exp["category"],
              f"error #{i}: category {got.get('category')} != {exp['category']}")
        check(got.get("logical_offset") == exp["logical_offset"],
              f"error #{i}: logical offset mismatch")
        check(got.get("delivery_id", "") == exp.get("delivery_id", ""),
              f"error #{i}: delivery id mismatch")
        check(got.get("record_start_logical") == exp.get("record_start_logical"),
              f"error #{i}: record start mismatch")
        canonical.append({
            "category": exp["category"],
            "logical_offset": exp["logical_offset"],
            "delivery_id": exp.get("delivery_id", ""),
            "record_start_logical": exp.get("record_start_logical"),
        })
    return canonical


def verify_pending(corpus: Path, out: Path) -> list[dict[str, Any]]:
    expected_path = corpus / "pending_expected.jsonl"
    expected = read_jsonl(expected_path)
    actual = read_jsonl(out / "pending.jsonl")
    manifest = load_manifest(corpus)
    if not expected_path.exists():
        check(not actual, f"unexpected pending deliveries in {out}")
        return []
    check(len(actual) == len(expected),
          f"pending count mismatch in {out}: {len(actual)} != {len(expected)}")
    canonical: list[dict[str, Any]] = []
    for i, (got, exp) in enumerate(zip(actual, expected)):
        check(got.get("delivery_id") == exp["delivery_id"],
              f"pending #{i}: delivery id mismatch")
        check(got.get("start_logical") == exp["start_logical"],
              f"pending #{i}: start logical mismatch")
        check(got.get("current_logical") == exp["current_logical"],
              f"pending #{i}: current logical mismatch")
        sf, so = locate(manifest, exp["start_logical"])
        cf, co = locate(manifest, exp["current_logical"])
        check(got.get("start_file") == sf and got.get("start_offset") == so,
              f"pending #{i}: start file/offset mismatch")
        check(got.get("current_file") == cf and got.get("current_offset") == co,
              f"pending #{i}: current file/offset mismatch")
        canonical.append(dict(exp))
    return canonical


def run_kernel(corpus: Path, out: Path, feed: str, *,
               measure: bool = False, no_raw: bool = False) -> dict[str, Any]:
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    cmd = [str(KERNEL), "--input", str(corpus / "rotations"), "--out", str(out),
           "--feed", feed]
    if no_raw:
        cmd.append("--no-raw")
    start = time.perf_counter()
    if measure and shutil.which("/usr/bin/time"):
        timed = ["/usr/bin/time", "-v"] + cmd
        proc = subprocess.run(timed, capture_output=True, text=True)
        stderr = proc.stderr
    else:
        proc = subprocess.run(cmd, capture_output=True, text=True)
        stderr = proc.stderr
    elapsed = time.perf_counter() - start
    if proc.returncode != 0:
        raise CheckFailure(f"kernel failed ({feed}): {proc.stderr[-2000:]}")
    summary = json.loads((out / "summary.json").read_text(encoding="utf-8"))
    rss = int(summary.get("peak_rss_kib", 0))
    if measure:
        for line in stderr.splitlines():
            if "Maximum resident set size" in line:
                try:
                    rss = max(rss, int(line.split(":", 1)[1].strip()))
                except ValueError:
                    pass
    return {"elapsed": elapsed, "rss_kib": rss, "summary": summary,
            "stderr": stderr}


def assert_corpus(corpus: Path, out: Path, *, full_entry_check: bool = True,
                  require_raw: bool = True) -> None:
    verify_deliveries(corpus, out, full_entry_check=full_entry_check,
                      require_raw=require_raw)
    verify_errors(corpus, out)
    verify_pending(corpus, out)


def fresh(path: Path) -> Path:
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True)
    return path


def split_variant(source: Path, target: Path, cuts: list[int]) -> Path:
    fresh(target)
    subprocess.run(
        [sys.executable, str(GEN), "split", str(source / "stream.sdr"),
         "--out", str(target), "--cuts", ",".join(str(c) for c in cuts)],
        check=True,
    )
    shutil.copy2(source / "stream.sdr", target / "stream.sdr")
    # Truth is boundary-independent; copy it into the split directory.
    for name in ("truth.jsonl", "errors_expected.jsonl", "pending_expected.jsonl"):
        src = source / name
        if src.exists():
            shutil.copy2(src, target / name)
    return target


def canonical_deliveries(corpus: Path, out: Path,
                         require_raw: bool = True) -> list[dict[str, Any]]:
    return verify_deliveries(corpus, out, full_entry_check=False,
                             require_raw=require_raw)


def run_small_suite(work: Path, modes: list[str]) -> None:
    print("== functional corpus: exact deliveries, offsets and literal bytes ==")
    functional = fresh(work / "functional")
    subprocess.run([sys.executable, str(GEN), "functional", "--out", str(functional)],
                   check=True)
    baseline = None
    first_out: Path | None = None
    for mode in modes:
        out = work / "out-functional" / mode.replace(":", "_")
        stats = run_kernel(functional, out, mode)
        assert_corpus(functional, out)
        if first_out is None:
            first_out = out
        else:
            for name in ("deliveries.jsonl", "errors.jsonl", "pending.jsonl"):
                check((first_out / name).read_bytes() == (out / name).read_bytes(),
                      f"feed mode {mode} changed {name} byte-for-byte")
        projection = canonical_deliveries(functional, out)
        if baseline is None:
            baseline = projection
        else:
            check(projection == baseline, f"feed mode {mode} changed delivery projection")
        print(f"  {mode:>12}: {len(projection)} deliveries, {stats['elapsed']:.3f}s, "
              f"{stats['rss_kib'] / 1024:.1f} MiB RSS")

    stream = (functional / "stream.sdr").read_bytes()
    variants = []
    variants.append((functional, "original split"))
    for idx, cuts in enumerate((
        list(range(1, len(stream), 13)),
        [7, 31, 64, 129, 257, len(stream) // 2, len(stream) - 2, len(stream)],
    )):
        target = fresh(work / f"split-functional-{idx}")
        split_variant(functional, target, cuts)
        variants.append((target, f"variant {idx}"))
    variant_projection = None
    for corpus, label in variants:
        out = work / "out-variants" / label.replace(" ", "_")
        run_kernel(corpus, out, "byte")
        assert_corpus(corpus, out)
        projection = canonical_deliveries(corpus, out)
        if variant_projection is None:
            variant_projection = projection
        else:
            check(projection == variant_projection,
                  f"rotation split {label} changed canonical deliveries")
    print(f"  rotation variants: {len(variants)} splits identical")

    print("== malformed records, bad escapes, bad end markers and EOF pending ==")
    faults = fresh(work / "faults")
    subprocess.run([sys.executable, str(GEN), "faults", "--out", str(faults)],
                   check=True)
    for mode in ("byte", "bytes:1048576"):
        out = work / "out-faults" / mode.replace(":", "_")
        run_kernel(faults, out, mode)
        assert_corpus(faults, out)
    print("  fault categories, offsets and delivered prefix/suffix records match")

    pending = fresh(work / "pending")
    subprocess.run([sys.executable, str(GEN), "pending", "--out", str(pending)],
                   check=True)
    out = work / "out-pending"
    run_kernel(pending, out, "bytes:1048576")
    assert_corpus(pending, out)
    check((out / "pending.jsonl").read_text(encoding="utf-8").strip() != "",
          "pending query did not report an unclosed delivery")
    history = read_jsonl(out / "pending-history.jsonl")
    check(any(row.get("pending") for row in history),
          "pending history never exposed a live in-flight delivery")
    print("  pending live file/offset and final unclosed list match")


def run_retention_suite(work: Path) -> None:
    print("== retention: unlink consumed files while a delivery is still open ==")
    base = fresh(work / "retention-source")
    subprocess.run([sys.executable, str(GEN), "functional", "--out", str(base)],
                   check=True)
    stream = (base / "stream.sdr").read_bytes()
    corpus = fresh(work / "retention")
    split_variant(base, corpus, list(range(1, len(stream), 9)))
    out = work / "out-retention"
    run_kernel(corpus, out, "byte")
    # Files are still present because run_kernel has no unlink switch. Run a
    # separate copy with --unlink-consumed and compare canonical output.
    corpus2 = fresh(work / "retention-unlinked")
    shutil.copytree(corpus / "rotations", corpus2 / "rotations")
    for name in ("truth.jsonl", "errors_expected.jsonl", "pending_expected.jsonl"):
        src = corpus / name
        if src.exists():
            shutil.copy2(src, corpus2 / name)
    shutil.copy2(corpus / "manifest.json", corpus2 / "manifest.json")
    shutil.copy2(corpus / "stream.sdr", corpus2 / "stream.sdr")
    out2 = work / "out-retention-unlinked"
    if out2.exists():
        shutil.rmtree(out2)
    out2.mkdir(parents=True)
    proc = subprocess.run(
        [str(KERNEL), "--input", str(corpus2 / "rotations"), "--out", str(out2),
         "--feed", "byte", "--unlink-consumed", "--status-every", "32"],
        capture_output=True, text=True,
    )
    check(proc.returncode == 0, f"retention run failed: {proc.stderr[-1000:]}")
    assert_corpus(corpus2, out2)
    check(canonical_deliveries(corpus2, out2) == canonical_deliveries(corpus, out),
          "unlinking consumed rotations changed delivered records")
    remaining = list((corpus2 / "rotations").glob("*"))
    check(not remaining, "retention run did not unlink consumed files")
    print("  in-flight delivery survived early-file cleanup without split/duplication")


def run_perf_suite(work: Path, total_mib: int, full_check: bool) -> None:
    print(f"== performance and scale: {total_mib} MiB, 24 MiB rotations, >4 MiB block ==")
    corpus = fresh(work / "perf")
    subprocess.run(
        [sys.executable, str(GEN), "perf", "--out", str(corpus),
         "--total-mib", str(total_mib), "--max-file-mib", "24",
         "--big-block-mib", "5"],
        check=True,
    )
    results: dict[str, dict[str, Any]] = {}
    projection = None
    for mode in ("bytes:1048576", "byte"):
        out = work / "out-perf" / mode.replace(":", "_")
        stats = run_kernel(corpus, out, mode, measure=True)
        assert_corpus(corpus, out, full_entry_check=full_check)
        cur = canonical_deliveries(corpus, out)
        if projection is None:
            projection = cur
        else:
            check(cur == projection, f"{mode} changed the 160 MiB projection")
        check(stats["rss_kib"] <= RSS_192M_KIB,
              f"{mode}: peak RSS {stats['rss_kib']/1024:.1f} MiB > 192 MiB")
        check(stats["elapsed"] <= MAX_SECONDS_192M,
              f"{mode}: elapsed {stats['elapsed']:.1f}s > 35s")
        if stats["elapsed"] > 14 and stats["rss_kib"] > 320 * 1024:
            raise CheckFailure(f"{mode}: both time and memory exceeded")
        results[mode] = stats
        print(f"  {mode:>12}: {stats['elapsed']:.2f}s, "
              f"{stats['rss_kib']/1024:.1f} MiB RSS, {len(cur)} deliveries")

    # Same bytes, many more rotation files: RSS must not follow file count.
    total = (corpus / "stream.sdr").stat().st_size
    cuts = list(range(MIB, total, MIB))
    many = fresh(work / "perf-many-files")
    split_variant(corpus, many, cuts)
    out_many = work / "out-perf-many"
    stats_many = run_kernel(many, out_many, "bytes:1048576", measure=True, no_raw=True)
    assert_corpus(many, out_many, full_entry_check=False, require_raw=False)
    check(canonical_deliveries(many, out_many, require_raw=False) == projection,
          "1 MiB rotation split changed the 160 MiB delivery projection")
    delta = abs(stats_many["rss_kib"] - results["bytes:1048576"]["rss_kib"])
    check(delta <= 24 * 1024,
          f"RSS grew with rotation count by {delta/1024:.1f} MiB")
    check(stats_many["rss_kib"] <= RSS_192M_KIB,
          "many-file run exceeded 192 MiB RSS")
    print(f"  {len(cuts)+1} rotation files: {stats_many['rss_kib']/1024:.1f} MiB RSS "
          f"(delta {delta/1024:.1f} MiB)")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--quick", action="store_true", help="functional/fault/pending only")
    ap.add_argument("--full", action="store_true", help="run the 160 MiB gates too")
    ap.add_argument("--build", action="store_true", help="configure/build before checks")
    ap.add_argument("--work", type=Path, default=ROOT / "work" / "acceptance")
    ap.add_argument("--perf-mib", type=int, default=160)
    args = ap.parse_args()
    if not args.quick and not args.full:
        args.quick = True
    if args.build or not KERNEL.exists():
        subprocess.run(["cmake", "-S", str(ROOT), "-B", str(ROOT / "build"),
                        "-DCMAKE_BUILD_TYPE=Release"], check=True)
        subprocess.run(["cmake", "--build", str(ROOT / "build"), "--parallel"],
                       check=True)
    work = fresh(args.work)
    try:
        run_small_suite(work, ["byte", "bytes:1048576"])
        run_retention_suite(work)
        if args.full:
            run_perf_suite(work, args.perf_mib, full_check=False)
    except CheckFailure as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    print("ALL CHECKS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
