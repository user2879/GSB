#!/usr/bin/env python3
"""End-to-end acceptance for the AstroNotify/1 rectifier.

Generates deterministic corpora with the independent C++ oracle
(`astro_gen`), runs `astro_rectify` under every byte-chunking mode, and
compares every terminal target / summary / finding / latency tuple against
the generator manifest. Also enforces the latency, replacement-character and
throughput/RSS acceptance gates from the task statement.

Exit code is 0 only when every check passes. A JSON report is written to
work/acceptance/report.json.
"""

from __future__ import annotations

import json
import math
import subprocess
import sys
import time
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
GEN = BUILD / "astro_gen"
RECT = BUILD / "astro_rectify"
WORK = ROOT / "work" / "acceptance"
CORPUS_DIR = WORK / "corpus"
RUN_DIR = WORK / "runs"
QUERY_DIR = WORK / "query"
REPORT_PATH = WORK / "report.json"

MODES = [
    "byte",
    "bytes:1",
    "bytes:37",
    "bytes:4096",
    "chunk:1",
    "chunk:192",
    "chunk:1024",
    "full",
]

PROFILES = [
    ("functional", "101"),
    ("standard", "20261212"),
    ("large", "20261212"),
]

LATENCY_P95_LIMIT_NS = 120_000_000
LATENCY_MAX_LIMIT_NS = 400_000_000
COMBO_A_THROUGHPUT = 24.0
COMBO_A_RSS_KIB = 192 * 1024
COMBO_B_THROUGHPUT = 14.0
COMBO_B_RSS_KIB = 96 * 1024
COMBO_B_P95_RELAXED_NS = 200_000_000
REPLACEMENT_BYTES = b"\xef\xbf\xbd"
MIB = 1024.0 * 1024.0

TARGET_SCALES = {
    "large": (8 * 1024 * 1024, 40 * 1024 * 1024, 900, 4000),
}


class FailureCollector:
    def __init__(self) -> None:
        self.failures: list[str] = []
        self.checks: list[dict] = []

    def check(self, name: str, ok: bool, detail: str = "") -> bool:
        self.checks.append({"name": name, "ok": bool(ok), "detail": detail})
        if not ok:
            self.failures.append(f"{name}: {detail}")
        return bool(ok)


def load_json(path: Path):
    with path.open("r", encoding="utf-8") as handle:
        return json.load(handle)


def load_jsonl(path: Path) -> list[dict]:
    rows: list[dict] = []
    with path.open("r", encoding="utf-8") as handle:
        for line_number, line in enumerate(handle, 1):
            line = line.strip()
            if not line:
                continue
            try:
                rows.append(json.loads(line))
            except json.JSONDecodeError as error:
                raise RuntimeError(f"{path}:{line_number}: bad JSON: {error}") from error
    return rows


def run_command(command: list[str], timeout: int = 600) -> subprocess.CompletedProcess:
    return subprocess.run(
        command,
        cwd=str(ROOT),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )


def ensure_binaries() -> None:
    if GEN.exists() and RECT.exists():
        return
    print("Binaries missing; configuring and building with CMake...")
    configure = run_command(
        ["cmake", "-S", str(ROOT), "-B", str(BUILD), "-DCMAKE_BUILD_TYPE=Release"],
        timeout=300,
    )
    if configure.returncode != 0:
        sys.stderr.write(configure.stderr.decode("utf-8", "replace"))
        raise RuntimeError("cmake configure failed")
    build = run_command(["cmake", "--build", str(BUILD), "-j16"], timeout=900)
    if build.returncode != 0:
        sys.stderr.write(build.stderr.decode("utf-8", "replace"))
        raise RuntimeError("cmake build failed")


def generate_corpora() -> dict[str, dict]:
    WORK.mkdir(parents=True, exist_ok=True)
    corpora: dict[str, dict] = {}
    for profile, seed in PROFILES:
        directory = CORPUS_DIR / profile
        directory.mkdir(parents=True, exist_ok=True)
        stream_path = directory / "stream.bin"
        manifest_path = directory / "manifest.json"
        categories_path = directory / "categories.txt"
        started = time.perf_counter()
        result = run_command(
            [
                str(GEN),
                str(stream_path),
                str(manifest_path),
                str(categories_path),
                profile,
                seed,
            ],
            timeout=300,
        )
        elapsed = time.perf_counter() - started
        if result.returncode != 0:
            sys.stderr.write(result.stderr.decode("utf-8", "replace"))
            raise RuntimeError(f"generator failed for profile {profile}")
        manifest = load_json(manifest_path)
        manifest["_generator_stdout"] = result.stdout.decode("utf-8", "replace").strip()
        manifest["_generate_seconds"] = elapsed
        manifest["_stream_path"] = str(stream_path)
        manifest["_categories_path"] = str(categories_path)
        corpora[profile] = manifest
        print(
            f"[gen] {profile:10s} bytes={manifest['bytes']:>9d} "
            f"docs={manifest['document_count']:>5d} "
            f"targets={manifest['target_count']:>5d} "
            f"exits={manifest['exit_count']:>4d} ({elapsed:.2f}s)"
        )
    return corpora


TARGET_SCALAR_KEYS = [
    "target_id",
    "declared_category",
    "category",
    "revision",
    "last_effective_revision",
    "status",
    "known",
    "valid",
    "dispatchable",
    "quality_class",
    "revoke_reason",
    "first_offset",
    "last_offset",
    "pending_since_offset",
]


def field_tuple(field: dict) -> tuple:
    return (
        field["key"],
        field["text"],
        field["line_offset"],
        field["value_offset"],
    )


def compare_targets(manifest_targets: list[dict], output_targets: list[dict]) -> list[str]:
    diffs: list[str] = []
    expected = {target["target_id"]: target for target in manifest_targets}
    actual = {target["target_id"]: target for target in output_targets}
    missing = sorted(set(expected) - set(actual))
    extra = sorted(set(actual) - set(expected))
    if missing:
        diffs.append(f"targets missing from output: {missing[:20]}")
    if extra:
        diffs.append(f"unexpected targets in output: {extra[:20]}")
    for target_id in sorted(set(expected) & set(actual)):
        wanted = expected[target_id]
        got = actual[target_id]
        for key in TARGET_SCALAR_KEYS:
            if wanted.get(key) != got.get(key):
                diffs.append(
                    f"target {target_id!r} key {key}: "
                    f"manifest={wanted.get(key)!r} output={got.get(key)!r}"
                )
        wanted_fields = [field_tuple(field) for field in wanted.get("fields", [])]
        got_fields = [field_tuple(field) for field in got.get("fields", [])]
        if wanted_fields != got_fields:
            diffs.append(
                f"target {target_id!r} fields differ:\n"
                f"  manifest={wanted_fields[:6]}\n"
                f"  output={got_fields[:6]}"
            )
    return diffs


def compare_summary(manifest_summary: dict, output_summary: dict) -> list[str]:
    diffs: list[str] = []
    for key in [
        "dispatchable",
        "active",
        "revoked",
        "pending_correction",
        "truncated",
        "unknown_category",
    ]:
        if manifest_summary.get(key) != output_summary.get(key):
            diffs.append(
                f"summary {key}: manifest={manifest_summary.get(key)} "
                f"output={output_summary.get(key)}"
            )
    wanted_categories = {
        item["category"]: item["count"] for item in manifest_summary["categories"]
    }
    got_categories = {
        item["category"]: item["count"] for item in output_summary["categories"]
    }
    if wanted_categories != got_categories:
        diffs.append(
            f"summary categories differ: manifest={wanted_categories} "
            f"output={got_categories}"
        )
    return diffs


def finding_key(finding: dict) -> tuple:
    return (
        finding["category"],
        finding["target_id"],
        finding["offset"],
        finding["field_offset"],
    )


def compare_findings(manifest_findings: list[dict], output_findings: list[dict]) -> list[str]:
    wanted = Counter(finding_key(item) for item in manifest_findings)
    got = Counter(finding_key(item) for item in output_findings)
    if wanted == got:
        return []
    diffs: list[str] = []
    for key, count in (wanted - got).items():
        diffs.append(f"missing finding x{count}: {key}")
    for key, count in (got - wanted).items():
        diffs.append(f"unexpected finding x{count}: {key}")
    return diffs


def latency_struct_key(sample: dict) -> tuple:
    return (
        sample["target_id"],
        sample["doc_id"],
        sample["reason"],
        sample["end_offset"],
        sample["revision"],
    )


def percentile_ns(values: list[int], fraction: float) -> int:
    if not values:
        return 0
    ordered = sorted(values)
    index = min(len(ordered) - 1, math.ceil(fraction * len(ordered)) - 1)
    return ordered[index]


def scan_replacement_chars(paths: list[Path]) -> tuple[int, list[str]]:
    total = 0
    offenders: list[str] = []
    for path in paths:
        if not path.exists() or not path.is_file():
            continue
        data = path.read_bytes()
        count = data.count(REPLACEMENT_BYTES)
        if count:
            total += count
            offenders.append(f"{path}:{count}")
    return total, offenders


def run_mode(profile: str, manifest: dict, mode: str) -> dict:
    safe_mode = mode.replace(":", "_")
    out_dir = RUN_DIR / profile / safe_mode
    out_dir.mkdir(parents=True, exist_ok=True)
    stream_path = manifest["_stream_path"]
    categories_path = manifest["_categories_path"]
    started = time.perf_counter()
    result = run_command(
        [
            str(RECT),
            stream_path,
            str(out_dir),
            mode,
            "--categories",
            categories_path,
        ],
        timeout=600,
    )
    wall_seconds = time.perf_counter() - started
    record: dict = {
        "mode": mode,
        "out_dir": str(out_dir.relative_to(ROOT)),
        "returncode": result.returncode,
        "wall_seconds": round(wall_seconds, 6),
        "stderr_tail": result.stderr.decode("utf-8", "replace")[-500:],
    }
    if result.returncode != 0:
        record["diff_count"] = 10**9
        record["diffs"] = [f"rectifier exited {result.returncode}"]
        return record

    metrics = load_json(out_dir / "metrics.json")
    effective = load_jsonl(out_dir / "effective.jsonl")
    summary_out = load_json(out_dir / "summary.json")
    findings_out = load_jsonl(out_dir / "findings.jsonl")
    latencies_out = load_jsonl(out_dir / "latencies.jsonl")

    diffs: list[str] = []
    diffs.extend(compare_targets(manifest["targets"], effective))
    diffs.extend(compare_summary(manifest["summary"], summary_out))
    diffs.extend(compare_findings(manifest["findings"], findings_out))

    wanted_latency = [latency_struct_key(item) for item in manifest["latencies"]]
    got_latency = [latency_struct_key(item) for item in latencies_out]
    if wanted_latency != got_latency:
        mismatch = next(
            (
                index
                for index, (wanted, got) in enumerate(zip(wanted_latency, got_latency))
                if wanted != got
            ),
            min(len(wanted_latency), len(got_latency)),
        )
        diffs.append(
            f"latency tuple sequence differs at index {mismatch}: "
            f"manifest={wanted_latency[mismatch] if mismatch < len(wanted_latency) else None} "
            f"output={got_latency[mismatch] if mismatch < len(got_latency) else None} "
            f"counts manifest={len(wanted_latency)} output={len(got_latency)}"
        )

    latency_ns = [int(item["latency_ns"]) for item in latencies_out]
    p95_ns = percentile_ns(latency_ns, 0.95)
    max_ns = max(latency_ns, default=0)

    # Independent summary recomputation straight from the emitted set.
    recomputed: Counter = Counter()
    for target in effective:
        if target["status"] == "ACTIVE" and target["dispatchable"]:
            recomputed[target["category"]] += 1
    emitted_categories = Counter(
        {item["category"]: item["count"] for item in summary_out["categories"]}
    )
    if recomputed != emitted_categories:
        diffs.append(
            f"summary categories not in sync with effective set: "
            f"recomputed={dict(recomputed)} summary={dict(emitted_categories)}"
        )

    invariant_violations: list[str] = []
    for target in effective:
        if target["dispatchable"] and (
            target["status"] != "ACTIVE" or not target["valid"]
        ):
            invariant_violations.append(f"{target['target_id']} dispatchable but not ACTIVE")
        if target["status"] == "REVOKED" and target["dispatchable"]:
            invariant_violations.append(f"{target['target_id']} revoked but dispatchable")
        if target["status"] in {"PENDING_CORRECTION", "TRUNCATED"} and target["dispatchable"]:
            invariant_violations.append(
                f"{target['target_id']} {target['status']} but dispatchable"
            )
    diffs.extend(invariant_violations)

    replacement_count, offenders = scan_replacement_chars(
        [
            out_dir / "effective.jsonl",
            out_dir / "summary.json",
            out_dir / "findings.jsonl",
            out_dir / "latencies.jsonl",
            out_dir / "metrics.json",
            Path(manifest["_stream_path"]),
            CORPUS_DIR / profile / "manifest.json",
        ]
    )
    if replacement_count:
        diffs.append(f"U+FFFD replacement bytes found: {offenders}")

    byte_count = int(metrics["bytes"])
    wall_throughput = (byte_count / MIB) / wall_seconds if wall_seconds > 0 else 0.0
    record.update(
        {
            "diff_count": len(diffs),
            "diffs": diffs[:25],
            "diff_total": len(diffs),
            "notices": metrics["notices"],
            "targets": metrics["targets"],
            "findings": metrics["findings"],
            "latency_count": len(latencies_out),
            "p95_ns": p95_ns,
            "max_ns": max_ns,
            "rectify_seconds": metrics["rectify_seconds"],
            "throughput_mib_per_s": metrics["throughput_mib_per_s"],
            "wall_mib_per_s": round(wall_throughput, 3),
            "peak_rss_kib": metrics["peak_rss_kib"],
            "replacement_chars": replacement_count,
        }
    )
    return record


def run_query_probes(profile: str, manifest: dict, collector: FailureCollector) -> list[dict]:
    query_dir = QUERY_DIR / profile
    query_dir.mkdir(parents=True, exist_ok=True)
    expected_by_id = {target["target_id"]: target for target in manifest["targets"]}
    results: list[dict] = []
    for probe_id in manifest.get("probes", []):
        result = run_command(
            [
                str(RECT),
                manifest["_stream_path"],
                str(query_dir),
                "full",
                "--categories",
                manifest["_categories_path"],
                "--query",
                probe_id,
            ],
            timeout=300,
        )
        item: dict = {"id": probe_id, "returncode": result.returncode}
        if result.returncode != 0:
            item["ok"] = False
            item["detail"] = result.stderr.decode("utf-8", "replace")[-300:]
            collector.check(f"query:{profile}:{probe_id}", False, item["detail"])
            results.append(item)
            continue
        stdout = result.stdout.decode("utf-8", "strict").strip().splitlines()
        if not stdout:
            item["ok"] = False
            item["detail"] = "empty query stdout"
            collector.check(f"query:{profile}:{probe_id}", False, "empty stdout")
            results.append(item)
            continue
        try:
            queried = json.loads(stdout[-1])
        except json.JSONDecodeError as error:
            item["ok"] = False
            item["detail"] = f"bad query JSON: {error}"
            collector.check(f"query:{profile}:{probe_id}", False, item["detail"])
            results.append(item)
            continue
        wanted = expected_by_id.get(probe_id)
        if wanted is None:
            ok = queried.get("known") is False and queried.get("status") == "UNKNOWN"
            detail = f"unknown probe returned {queried.get('status')} known={queried.get('known')}"
        else:
            diffs = compare_targets([wanted], [queried])
            ok = not diffs
            detail = "; ".join(diffs[:3])
        item.update({"ok": ok, "status": queried.get("status"), "detail": detail})
        collector.check(f"query:{profile}:{probe_id}", ok, detail)
        results.append(item)
    return results


def main() -> int:
    collector = FailureCollector()
    ensure_binaries()
    corpora = generate_corpora()

    report: dict = {
        "generated_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "modes": MODES,
        "profiles": {},
        "query_checks": {},
        "performance": {},
    }

    for profile, manifest in corpora.items():
        profile_report: dict = {"manifest": {
            "bytes": manifest["bytes"],
            "document_count": manifest["document_count"],
            "target_count": manifest["target_count"],
            "exit_count": manifest["exit_count"],
            "findings": len(manifest["findings"]),
        }, "runs": {}}

        if profile in TARGET_SCALES:
            min_bytes, max_bytes, min_docs, max_docs = TARGET_SCALES[profile]
            collector.check(
                f"scale:{profile}:bytes",
                min_bytes <= manifest["bytes"] <= max_bytes,
                f"bytes={manifest['bytes']} outside [{min_bytes},{max_bytes}]",
            )
            collector.check(
                f"scale:{profile}:documents",
                min_docs <= manifest["document_count"] <= max_docs,
                f"documents={manifest['document_count']} outside [{min_docs},{max_docs}]",
            )

        for mode in MODES:
            print(f"[run] {profile:10s} {mode:12s} ...", flush=True)
            record = run_mode(profile, manifest, mode)
            profile_report["runs"][mode] = record
            if record["returncode"] != 0:
                collector.check(
                    f"mode:{profile}:{mode}:exit", False, record.get("stderr_tail", "")
                )
                continue
            collector.check(
                f"mode:{profile}:{mode}:terminal-set",
                record["diff_count"] == 0,
                f"{record['diff_total']} differences; first: "
                f"{record['diffs'][0] if record['diffs'] else ''}",
            )
            collector.check(
                f"mode:{profile}:{mode}:notice-count",
                record["notices"] == manifest["document_count"],
                f"metrics.notices={record['notices']} "
                f"manifest={manifest['document_count']}",
            )
            collector.check(
                f"mode:{profile}:{mode}:latency-p95",
                record["p95_ns"] <= LATENCY_P95_LIMIT_NS,
                f"p95={record['p95_ns']}ns limit={LATENCY_P95_LIMIT_NS}",
            )
            collector.check(
                f"mode:{profile}:{mode}:latency-max",
                record["max_ns"] <= LATENCY_MAX_LIMIT_NS,
                f"max={record['max_ns']}ns limit={LATENCY_MAX_LIMIT_NS}",
            )
            collector.check(
                f"mode:{profile}:{mode}:replacement-chars",
                record["replacement_chars"] == 0,
                f"replacement={record['replacement_chars']}",
            )
            print(
                f"        diffs={record['diff_count']} "
                f"thr={record['throughput_mib_per_s']:8.1f} MiB/s "
                f"wall={record['wall_mib_per_s']:8.1f} "
                f"rss={record['peak_rss_kib']:6d} KiB "
                f"p95={record['p95_ns']:6d}ns max={record['max_ns']:6d}ns"
            )

        report["profiles"][profile] = profile_report
        report["query_checks"][profile] = run_query_probes(
            profile, manifest, collector
        )

    large_runs = report["profiles"]["large"]["runs"]
    perf_modes = ["chunk:1024", "full", "byte"]
    perf_evaluation = {}
    for mode in perf_modes:
        record = large_runs.get(mode, {})
        if record.get("returncode") != 0:
            continue
        throughput = float(record["throughput_mib_per_s"])
        rss_kib = int(record["peak_rss_kib"])
        p95_ns = int(record["p95_ns"])
        combo_a = throughput >= COMBO_A_THROUGHPUT and rss_kib <= COMBO_A_RSS_KIB
        combo_b = (
            throughput >= COMBO_B_THROUGHPUT
            and rss_kib <= COMBO_B_RSS_KIB
            and p95_ns <= COMBO_B_P95_RELAXED_NS
        )
        perf_evaluation[mode] = {
            "throughput_mib_per_s": throughput,
            "wall_mib_per_s": record["wall_mib_per_s"],
            "peak_rss_kib": rss_kib,
            "peak_rss_mib": round(rss_kib / 1024.0, 2),
            "p95_ns": p95_ns,
            "max_ns": record["max_ns"],
            "combo_a": combo_a,
            "combo_b": combo_b,
            "passes": combo_a or combo_b,
        }
    designated = perf_evaluation.get("chunk:1024", {})
    perf_pass = bool(designated.get("passes"))
    collector.check(
        "performance:large:chunk:1024:combo",
        perf_pass,
        "designated chunk:1024 run must satisfy combo A "
        "(>=24 MiB/s and <=192 MiB RSS) or combo B "
        "(>=14 MiB/s and <=96 MiB RSS with P95<=200ms)",
    )
    report["performance"] = {
        "designated_mode": "chunk:1024",
        "thresholds": {
            "combo_a": {
                "throughput_mib_per_s": COMBO_A_THROUGHPUT,
                "rss_kib": COMBO_A_RSS_KIB,
            },
            "combo_b": {
                "throughput_mib_per_s": COMBO_B_THROUGHPUT,
                "rss_kib": COMBO_B_RSS_KIB,
                "p95_ns_max": COMBO_B_P95_RELAXED_NS,
            },
            "latency_p95_ns": LATENCY_P95_LIMIT_NS,
            "latency_max_ns": LATENCY_MAX_LIMIT_NS,
        },
        "runs": perf_evaluation,
        "pass": perf_pass,
    }

    # Required explicit quality classes must appear with locatable offsets.
    functional_findings = corpora["functional"]["findings"]
    finding_categories = Counter(item["category"] for item in functional_findings)
    for required in ["EMPTY_FIELD", "SINGLE_FIELD", "TRUNCATED_TARGET"]:
        collector.check(
            f"quality-class:{required}",
            finding_categories.get(required, 0) > 0,
            f"functional manifest findings count={finding_categories.get(required, 0)}",
        )
    functional_bytes = corpora["functional"]["bytes"]
    for finding in functional_findings:
        if finding["category"] in {"EMPTY_FIELD", "SINGLE_FIELD", "TRUNCATED_TARGET"}:
            ok = (
                0 <= finding["offset"] <= functional_bytes
                and 0 <= finding["field_offset"] <= functional_bytes
            )
            if not ok:
                collector.check(
                    f"quality-offset:{finding['category']}:{finding['target_id']}",
                    False,
                    f"offset={finding['offset']} field_offset={finding['field_offset']} "
                    f"bytes={functional_bytes}",
                )

    report["checks"] = collector.checks
    report["failures"] = collector.failures
    report["verdict"] = "PASS" if not collector.failures else "FAIL"
    REPORT_PATH.parent.mkdir(parents=True, exist_ok=True)
    with REPORT_PATH.open("w", encoding="utf-8") as handle:
        json.dump(report, handle, ensure_ascii=False, indent=2)

    print("\n" + "=" * 72)
    print(f"ACCEPTANCE VERDICT: {report['verdict']}")
    print(f"report: {REPORT_PATH.relative_to(ROOT)}")
    perf = report["performance"].get("runs", {}).get("chunk:1024", {})
    if perf:
        print(
            f"perf(chunk:1024): thr={perf.get('throughput_mib_per_s')} MiB/s "
            f"rss={perf.get('peak_rss_mib')} Mi "
            f"p95={perf.get('p95_ns')}ns "
            f"comboA={perf.get('combo_a')} comboB={perf.get('combo_b')}"
        )
    if collector.failures:
        print(f"\n{len(collector.failures)} failure(s):")
        for failure in collector.failures[:40]:
            print(f"  - {failure}")
        return 1
    print(f"all {len(collector.checks)} checks passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as error:  # noqa: BLE001 - top-level harness guard
        print(f"acceptance harness error: {error}", file=sys.stderr)
        raise
