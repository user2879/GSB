"""Command line interface for the deterministic vibration inference component."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
import time
from typing import Any, Sequence

from .generate import write_benchmark_corpus, write_sample_corpus
from .model import ModelConfigError, write_model_config
from .pipeline import (
    compare_results_to_reference,
    load_reference,
    run_pipeline,
    write_reference,
)
from .schema import CorpusError, json_safe


def _write_json(path: Path, payload: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(json_safe(payload), ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def _print(payload: Any) -> None:
    print(json.dumps(json_safe(payload), ensure_ascii=False, indent=2))


def _ensure_model(path: Path, *, force: bool = False) -> Path:
    if force or not path.exists():
        write_model_config(path.parent)
    return path


def command_init_model(args: argparse.Namespace) -> int:
    model_dir = Path(args.out)
    config = write_model_config(
        model_dir,
        seed=args.seed,
        feature_dim=args.feature_dim,
        hidden_dim=args.hidden_dim,
        direct_confidence=args.direct_confidence,
        review_margin=args.review_margin,
    )
    _print(
        {
            "model_config": str(config.path),
            "weights": str(config.weights_path),
            "model": config.architecture_dict(),
        }
    )
    return 0


def command_generate(args: argparse.Namespace) -> int:
    out = Path(args.out)
    if args.kind == "sample":
        manifest = write_sample_corpus(out, seed=args.seed)
    else:
        manifest = write_benchmark_corpus(
            out,
            devices=args.devices,
            average_length=args.average_length,
            seed=args.seed,
            null_invalid=args.null_invalid,
        )
    _print(manifest)
    return 0


def command_reference(args: argparse.Namespace) -> int:
    manifest = write_reference(args.corpus, args.config, args.out)
    _print(manifest)
    return 0


def _report_pass(report: dict[str, Any]) -> bool:
    comparison = report.get("comparison", {})
    mask = report.get("mask_audit", {})
    follow_up = report.get("follow_up", {})
    resource = report.get("resource", {})
    threshold_ok = True
    if comparison.get("reference_available"):
        threshold_ok = bool(
            comparison.get("status_limit_pass")
            and comparison.get("confidence_limit_pass")
            and comparison.get("pooled_limit_pass")
            and comparison.get("identity_correct")
        )
    mask_ok = bool(
        mask.get("non_effective_positions_counted") == 0
        and mask.get("devices_with_non_effective_positions_counted") == 0
        and abs(float(mask.get("effective_position_coverage", 0.0)) - 1.0) <= 1e-12
        and mask.get("devices_dropped") == 0
        and mask.get("truncated_positions") == 0
        and mask.get("substituted_positions") == 0
    )
    counts_ok = bool(
        follow_up.get("sum_matches_input")
        and int(follow_up.get("direct", 0))
        + int(follow_up.get("review", 0))
        + int(follow_up.get("undecidable", 0))
        == int(follow_up.get("total", -1))
    )
    resource_ok = bool(resource.get("pass", {}).get("any_allowed_combination_pass"))
    return threshold_ok and mask_ok and counts_ok and resource_ok


def _report_summary(report: dict[str, Any]) -> dict[str, Any]:
    return {
        "records": report.get("input", {}).get("records"),
        "batch_size": report.get("input", {}).get("batch_size"),
        "batching": report.get("batching"),
        "comparison": report.get("comparison"),
        "mask_audit": report.get("mask_audit"),
        "follow_up": report.get("follow_up"),
        "resource": report.get("resource"),
        "pass": _report_pass(report),
    }


def command_run(args: argparse.Namespace) -> int:
    report = run_pipeline(
        args.corpus,
        args.config,
        args.out,
        batch_size=args.batch_size,
        reference_path=args.reference,
    )
    summary = _report_summary(report)
    if args.summary_out:
        _write_json(Path(args.summary_out), summary)
    _print(summary)
    return 0 if summary["pass"] else 2


def command_compare(args: argparse.Namespace) -> int:
    report = json.loads(Path(args.report).read_text(encoding="utf-8"))
    comparison = compare_results_to_reference(report["results"], load_reference(args.reference))
    _print(comparison)
    return 0 if (
        comparison["status_limit_pass"]
        and comparison["confidence_limit_pass"]
        and comparison["pooled_limit_pass"]
        and comparison["identity_correct"]
    ) else 2


def command_benchmark(args: argparse.Namespace) -> int:
    started = time.perf_counter()
    out = Path(args.out)
    config_path = Path(args.config)
    _ensure_model(config_path)
    corpus_manifest = write_benchmark_corpus(
        out,
        devices=args.devices,
        average_length=args.average_length,
        seed=args.seed,
        null_invalid=args.null_invalid,
    )
    corpus_path = Path(corpus_manifest["corpus"]["path"])
    reference_path = Path(args.reference) if args.reference else out / f"reference_{args.average_length}.jsonl"
    if args.force or not reference_path.exists():
        write_reference(corpus_path, config_path, reference_path)
    report_path = out / f"report_{args.average_length}.json"
    child_summary_path = out / f"summary_{args.average_length}.json"
    command = [
        sys.executable,
        "-m",
        "vibstate",
        "run",
        "--corpus",
        str(corpus_path),
        "--config",
        str(config_path),
        "--reference",
        str(reference_path),
        "--out",
        str(report_path),
        "--summary-out",
        str(child_summary_path),
        "--batch-size",
        str(args.batch_size),
    ]
    completed = subprocess.run(command, text=True, capture_output=True)
    if not child_summary_path.exists():
        raise RuntimeError(
            "benchmark inference process did not produce a summary: "
            + (completed.stderr or completed.stdout)
        )
    summary = json.loads(child_summary_path.read_text(encoding="utf-8"))
    summary["benchmark"] = {
        "devices": args.devices,
        "target_average_length": args.average_length,
        "actual_average_length": corpus_manifest["corpus"]["average_length"],
        "batch_size": args.batch_size,
        "corpus": corpus_manifest["corpus"],
        "reference": str(reference_path),
        "report": str(report_path),
        "wall_seconds_including_generation_and_reference": time.perf_counter() - started,
    }
    summary_path = out / f"summary_{args.average_length}.json"
    _write_json(summary_path, summary)
    _print(summary)
    return 0 if summary["pass"] and completed.returncode in (0, 2) else 2


def command_verify(args: argparse.Namespace) -> int:
    report = json.loads(Path(args.report).read_text(encoding="utf-8"))
    summary = _report_summary(report)
    if args.reference:
        summary["comparison"] = compare_results_to_reference(
            report["results"], load_reference(args.reference)
        )
        summary["pass"] = _report_pass({**report, "comparison": summary["comparison"]})
    _print(summary)
    return 0 if summary["pass"] else 2


def command_all(args: argparse.Namespace) -> int:
    root = Path(args.root)
    model_config = root / "model" / "model_config.json"
    _ensure_model(model_config, force=args.force)
    sample_dir = root / "data" / "sample"
    write_sample_corpus(sample_dir, seed=args.seed)
    corpus = sample_dir / "corpus.jsonl"
    reference = sample_dir / "reference.jsonl"
    write_reference(corpus, model_config, reference)
    report_path = root / "artifacts" / "sample_report.json"
    report = run_pipeline(
        corpus,
        model_config,
        report_path,
        batch_size=args.batch_size,
        reference_path=reference,
    )
    summary = _report_summary(report)
    summary["paths"] = {
        "model_config": str(model_config),
        "corpus": str(corpus),
        "reference": str(reference),
        "report": str(report_path),
    }
    _print(summary)
    return 0 if summary["pass"] else 2


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="python -m vibstate",
        description="Mask-correct fixed-weight vibration batch inference",
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    init_model = subparsers.add_parser("init-model", help="write deterministic fixed weights")
    init_model.add_argument("--out", default="model")
    init_model.add_argument("--seed", type=int, default=20261211)
    init_model.add_argument("--feature-dim", type=int, default=6)
    init_model.add_argument("--hidden-dim", type=int, default=24)
    init_model.add_argument("--direct-confidence", type=float, default=0.45)
    init_model.add_argument("--review-margin", type=float, default=0.05)
    init_model.set_defaults(func=command_init_model)

    generate = subparsers.add_parser("generate", help="write a local corpus")
    generate.add_argument("--kind", choices=("sample", "benchmark"), default="sample")
    generate.add_argument("--out", required=True)
    generate.add_argument("--devices", type=int, default=4000)
    generate.add_argument("--average-length", type=int, default=512)
    generate.add_argument("--seed", type=int, default=20261211)
    generate.add_argument("--null-invalid", action="store_true")
    generate.set_defaults(func=command_generate)

    reference = subparsers.add_parser("reference", help="run the legacy one-record path")
    reference.add_argument("--corpus", required=True)
    reference.add_argument("--config", default="model/model_config.json")
    reference.add_argument("--out", required=True)
    reference.set_defaults(func=command_reference)

    run = subparsers.add_parser("run", help="run masked batch inference")
    run.add_argument("--corpus", required=True)
    run.add_argument("--config", default="model/model_config.json")
    run.add_argument("--reference")
    run.add_argument("--out", required=True)
    run.add_argument("--summary-out")
    run.add_argument("--batch-size", type=int, default=32)
    run.set_defaults(func=command_run)

    compare = subparsers.add_parser("compare", help="compare a report with a reference")
    compare.add_argument("--report", required=True)
    compare.add_argument("--reference", required=True)
    compare.set_defaults(func=command_compare)

    benchmark = subparsers.add_parser("benchmark", help="generate and run a full resource band")
    benchmark.add_argument("--out", required=True)
    benchmark.add_argument("--config", default="model/model_config.json")
    benchmark.add_argument("--devices", type=int, default=4000)
    benchmark.add_argument("--average-length", type=int, choices=(512, 2048), default=512)
    benchmark.add_argument("--batch-size", type=int, default=32)
    benchmark.add_argument("--seed", type=int, default=20261211)
    benchmark.add_argument("--reference")
    benchmark.add_argument("--null-invalid", action="store_true")
    benchmark.add_argument("--force", action="store_true")
    benchmark.set_defaults(func=command_benchmark)

    verify = subparsers.add_parser("verify", help="recheck an existing report")
    verify.add_argument("--report", required=True)
    verify.add_argument("--reference")
    verify.set_defaults(func=command_verify)

    all_parser = subparsers.add_parser("all", help="build model, sample, reference and report")
    all_parser.add_argument("--root", default=".")
    all_parser.add_argument("--seed", type=int, default=20261211)
    all_parser.add_argument("--batch-size", type=int, default=32)
    all_parser.add_argument("--force", action="store_true")
    all_parser.set_defaults(func=command_all)
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except (CorpusError, ModelConfigError, OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
