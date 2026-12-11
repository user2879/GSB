from __future__ import annotations

import json
import os
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

from .io import atomic_write_json


def _memory_allowed(elapsed: float, rss_mib: float) -> tuple[bool, str | None]:
    if rss_mib <= 384.0 and elapsed <= 150.0:
        return True, "rss<=384MiB and wall<=150s"
    if elapsed <= 90.0 and rss_mib <= 640.0:
        return True, "wall<=90s and rss<=640MiB"
    return False, None


def run_child_measured(command: list[str], *, env: dict[str, str] | None = None) -> dict[str, Any]:
    child_env = dict(os.environ)
    if env:
        child_env.update(env)
    child_env.setdefault("OMP_NUM_THREADS", "1")
    child_env.setdefault("OPENBLAS_NUM_THREADS", "1")
    child_env.setdefault("MKL_NUM_THREADS", "1")
    child_env.setdefault("NUMEXPR_NUM_THREADS", "1")
    started = time.perf_counter()
    process = subprocess.Popen(
        command,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        env=child_env,
    )
    pid, status, usage = os.wait4(process.pid, 0)
    elapsed = time.perf_counter() - started
    process.returncode = os.waitstatus_to_exitcode(status)
    stdout, stderr = process.communicate()
    peak_mib = float(usage.ru_maxrss) / 1024.0
    return {
        "command": command,
        "returncode": process.returncode,
        "stdout": stdout,
        "stderr": stderr,
        "wall_seconds": float(elapsed),
        "peak_rss_mib": peak_mib,
    }


def run_benchmark(
    *,
    corpus: str,
    config: str,
    archive: str,
    vocab: str,
    out_dir: str,
    report: str | None = None,
    word_counts: str | None = None,
    samples: int | None = None,
) -> dict[str, Any]:
    output = Path(out_dir)
    output.mkdir(parents=True, exist_ok=True)
    state_path = output / "embeddings.npz"
    report_path = Path(report) if report else output / "report.json"
    command = [
        sys.executable,
        "-m",
        "rootembed",
        "run",
        "--corpus",
        str(corpus),
        "--config",
        str(config),
        "--old-embeddings",
        str(archive),
        "--vocab",
        str(vocab),
        "--out",
        str(state_path),
        "--report",
        str(report_path),
        "--json",
    ]
    if word_counts:
        command.extend(["--word-counts", str(word_counts)])
    measured = run_child_measured(command)
    allowed, rule = _memory_allowed(measured["wall_seconds"], measured["peak_rss_mib"])
    summary: dict[str, Any] = {
        "schema": "rootembed.benchmark/1",
        "ok": bool(measured["returncode"] == 0 and allowed),
        "returncode": measured["returncode"],
        "samples": samples,
        "wall_seconds": measured["wall_seconds"],
        "peak_rss_mib": measured["peak_rss_mib"],
        "allowed": bool(allowed),
        "allowed_rule": rule,
        "limits": {
            "low_memory": {"peak_rss_mib": 384, "wall_seconds": 150},
            "low_latency": {"wall_seconds": 90, "peak_rss_mib": 640},
        },
        "state": str(state_path),
        "report": str(report_path),
        "stderr": measured["stderr"],
    }
    if report_path.exists():
        try:
            report_value = json.loads(report_path.read_text(encoding="utf-8"))
            summary["report_summary"] = report_value.get("summary")
            summary["report_audit"] = report_value.get("audit")
            summary["state_summary"] = report_value.get("state")
        except Exception:
            pass
    atomic_write_json(output / "summary.json", summary)
    return summary
