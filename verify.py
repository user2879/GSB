#!/usr/bin/env python3
"""One-command acceptance check for the rootembed delivery.

The default run is intentionally small.  Pass ``--full-scale`` to additionally
regenerate and measure the 12000-sample x 512-observation benchmark.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parent


def _run(command: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(command, cwd=ROOT, text=True, capture_output=True)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--skip-pytest", action="store_true")
    parser.add_argument("--full-scale", action="store_true")
    parser.add_argument("--scale-parity", action="store_true", help="also verify 3000x512 samples with 500+500 new words")
    parser.add_argument("--out", default="artifacts/verification.json")
    args = parser.parse_args(argv)
    checks: dict[str, object] = {}

    generate = _run([sys.executable, "-m", "rootembed", "generate", "sample", "--out", "."])
    checks["generate_sample"] = {"ok": generate.returncode == 0, "stderr": generate.stderr}
    if generate.returncode != 0:
        print(generate.stdout)
        print(generate.stderr, file=sys.stderr)
        return 1

    parity = _run([
        sys.executable,
        "-m",
        "rootembed",
        "parity",
        "--sample-root",
        "data/sample",
        "--out",
        "artifacts/parity_sample",
    ])
    checks["sample_parity"] = {"ok": parity.returncode == 0, "stderr": parity.stderr}

    verify = _run([
        sys.executable,
        "-m",
        "rootembed",
        "verify",
        "--state",
        "artifacts/parity_sample/one_shot.npz",
        "--old-embeddings",
        "model/old_embeddings.npz",
        "--report",
        "artifacts/parity_sample/one_shot.report.json",
        "--state-b",
        "artifacts/parity_sample/stage_b.npz",
        "--output",
        "artifacts/parity_sample/verification.json",
    ])
    checks["sample_verify"] = {"ok": verify.returncode == 0, "stderr": verify.stderr}

    if not args.skip_pytest:
        tests = _run([sys.executable, "-m", "pytest", "-q"])
        checks["pytest"] = {"ok": tests.returncode == 0, "stderr": tests.stderr, "stdout": tests.stdout}

    if args.full_scale:
        benchmark = _run([
            sys.executable,
            "-m",
            "rootembed",
            "benchmark",
            "--out",
            "artifacts/bench_full",
            "--samples",
            "12000",
            "--length",
            "512",
            "--old-vocab-size",
            "3000",
            "--new-words",
            "2000",
            "--dim",
            "64",
            "--cleanup-data",
        ])
        summary_path = ROOT / "artifacts/bench_full/summary.json"
        summary = json.loads(summary_path.read_text(encoding="utf-8")) if summary_path.exists() else None
        checks["full_scale_benchmark"] = {
            "ok": benchmark.returncode == 0 and summary is not None and bool(summary.get("ok")),
            "summary": summary,
            "stderr": benchmark.stderr,
        }

    if args.scale_parity:
        generated = _run([
            sys.executable,
            "-m",
            "rootembed",
            "generate",
            "parity",
            "--out",
            "artifacts/parity_scale_data",
            "--samples-per-stage",
            "1500",
            "--length",
            "512",
            "--old-vocab-size",
            "1000",
            "--new-a",
            "500",
            "--new-b",
            "500",
            "--dim",
            "48",
        ])
        parity_scale = _run([
            sys.executable,
            "-m",
            "rootembed",
            "parity",
            "--sample-root",
            "artifacts/parity_scale_data/data/sample",
            "--out",
            "artifacts/parity_scale",
        ]) if generated.returncode == 0 else generated
        parity_scale_json = ROOT / "artifacts/parity_scale/parity.json"
        parity_scale_value = (
            json.loads(parity_scale_json.read_text(encoding="utf-8"))
            if parity_scale_json.exists()
            else None
        )
        checks["scale_parity"] = {
            "ok": bool(
                generated.returncode == 0
                and parity_scale.returncode == 0
                and parity_scale_value
                and parity_scale_value.get("ok")
            ),
            "generation_stderr": generated.stderr,
            "parity_stderr": parity_scale.stderr,
            "verification": None if parity_scale_value is None else parity_scale_value.get("verification"),
        }

    ok = all(bool(item.get("ok")) for item in checks.values())
    payload = {
        "ok": ok,
        "checks": checks,
        "limits": {
            "peak_rss_mib_low": 384,
            "wall_seconds_low": 150,
            "wall_seconds_latency": 90,
            "peak_rss_mib_latency": 640,
        },
    }
    target = ROOT / args.out
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"ok": ok, "checks": {key: value.get("ok") for key, value in checks.items()}}, ensure_ascii=False, indent=2))
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
