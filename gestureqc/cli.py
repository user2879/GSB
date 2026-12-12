"""Command line interface for session-aware gesture clip review."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
import time
from typing import Any

from .generate import write_benchmark_corpus, write_sample_corpus
from .model import FixedGestureModel, ModelConfigError, load_config, write_model_config
from .pipeline import (
    peak_rss_mib,
    run_review,
    verify_review,
    write_deliverables,
    write_reference,
)
from .schema import CorpusError, load_records


def _json_print(payload: Any) -> None:
    print(json.dumps(payload, ensure_ascii=False, indent=2))


def _load_model_and_records(config_path: str | Path, corpus_path: str | Path, *, verify_weights: bool = True):
    config = load_config(config_path, verify_weights=verify_weights)
    semantics = str(config.raw.get("valid_range_semantics", "auto"))
    records = load_records(
        corpus_path,
        visibility_threshold=config.visibility_threshold,
        min_valid_frames=config.min_valid_frames,
        range_semantics=semantics,
    )
    return config, FixedGestureModel.from_config(config), records


def command_init_model(args: argparse.Namespace) -> int:
    config = write_model_config(args.out, seed=args.seed, hidden_dim=args.hidden_dim)
    _json_print(
        {
            "config": str(config.path),
            "weights": str(config.weights_path),
            "model_id": config.model_id,
            "weights_digest": config.expected_weights_digest,
        }
    )
    return 0


def command_generate(args: argparse.Namespace) -> int:
    if args.kind == "sample":
        summary = write_sample_corpus(args.out, seed=args.seed)
    else:
        output = Path(args.out)
        if output.suffix.lower() != ".npz":
            output = output / "corpus.npz"
        summary = write_benchmark_corpus(
            output,
            records=args.records,
            average_length=args.average_length,
            seed=args.seed,
            mixed=args.mixed,
        )
    _json_print(summary)
    return 0


def command_reference(args: argparse.Namespace) -> int:
    config, model, records = _load_model_and_records(args.config, args.corpus)
    summary = write_reference(records, model, args.out, max_batch_frames=args.max_batch_frames)
    summary["config"] = str(config.path)
    _json_print(summary)
    return 0


def _run_command(args: argparse.Namespace, *, verify: bool) -> int:
    started = time.perf_counter()
    config, model, records = _load_model_and_records(
        args.config, args.corpus, verify_weights=not args.skip_weights_check
    )
    if verify:
        report = verify_review(
            records,
            model,
            batch_size_min=args.batch_size_min,
            batch_size_max=args.batch_size_max,
            max_batch_frames=args.max_batch_frames,
            shuffle_seed=args.shuffle_seed,
            reference_path=args.reference,
        )
    else:
        report = run_review(
            records,
            model,
            precision=args.precision,
            batch_size=args.batch_size,
            max_batch_frames=args.max_batch_frames,
            shuffle_seed=args.shuffle_seed if args.shuffle_seed >= 0 else None,
            bucket_by_length=args.bucket_by_length,
            reference_path=args.reference,
        )
    report["end_to_end_seconds"] = time.perf_counter() - started
    report["process_peak_rss_mib"] = peak_rss_mib()
    paths = write_deliverables(report, args.out)
    summary = {
        "outputs": paths,
        "result_count": len(report["results"]),
        "precision": report["precision"],
        "review_counts": report["review"]["counts"],
        "review_total": report["review"]["total"],
        "comparison": report.get("comparison_to_full_precision_archive"),
        "precision_comparison": report.get("precision_comparison"),
        "batching_comparison": report.get("batching_comparison"),
        "length_isolation": report.get("length_isolation"),
        "resource": report.get("resource"),
        "pass": report.get("pass"),
    }
    _json_print(summary)
    return 0 if report.get("pass") else 2


def command_run(args: argparse.Namespace) -> int:
    return _run_command(args, verify=False)


def command_verify(args: argparse.Namespace) -> int:
    return _run_command(args, verify=True)


def command_all(args: argparse.Namespace) -> int:
    root = Path(args.root)
    model_dir = root / "model"
    config_path = model_dir / "model_config.json"
    if args.force or not config_path.exists():
        write_model_config(model_dir, seed=args.seed)
    sample = write_sample_corpus(root / "data" / "sample", seed=args.seed)
    config, model, records = _load_model_and_records(config_path, sample["path"])
    reference_path = root / "data" / "sample" / "reference.jsonl"
    write_reference(records, model, reference_path)
    report = verify_review(
        records,
        model,
        batch_size_min=args.batch_size_min,
        batch_size_max=args.batch_size_max,
        max_batch_frames=args.max_batch_frames,
        shuffle_seed=args.seed,
        reference_path=reference_path,
    )
    paths = write_deliverables(report, root / "artifacts" / "sample")
    summary = {
        "model_config": str(config.path),
        "corpus": sample["path"],
        "reference": str(reference_path),
        "outputs": paths,
        "records": len(records),
        "review_counts": report["review"]["counts"],
        "precision_comparison": report["precision_comparison"],
        "batching_comparison": report["batching_comparison"],
        "comparison": report["comparison_to_full_precision_archive"],
        "length_isolation": report["length_isolation"],
        "resource": report["resource"],
        "pass": report["pass"],
    }
    _json_print(summary)
    return 0 if report["pass"] else 2


def _resource_pass(records: int, seconds: float, peak_mib: float) -> dict[str, Any]:
    if records <= 1500:
        return {
            "target": "1500 clips / average 120",
            "time_limit_seconds": 360.0,
            "memory_limit_mib": 640.0,
            "pass": seconds <= 360.0 and peak_mib <= 640.0,
        }
    primary = seconds <= 1200.0 and peak_mib <= 768.0
    relaxed_memory = seconds <= 1560.0 and peak_mib <= 512.0
    return {
        "target": "6000 clips / average 120 / mixed lengths",
        "primary_time_limit_seconds": 1200.0,
        "primary_memory_limit_mib": 768.0,
        "relaxed_memory_time_limit_seconds": 1560.0,
        "relaxed_memory_limit_mib": 512.0,
        "primary_pass": primary,
        "relaxed_memory_pass": relaxed_memory,
        "pass": primary or relaxed_memory,
    }


def command_benchmark(args: argparse.Namespace) -> int:
    output = Path(args.out)
    output.mkdir(parents=True, exist_ok=True)
    corpus = Path(args.corpus) if args.corpus else output / "corpus.npz"
    if not corpus.exists() or args.force:
        write_benchmark_corpus(
            corpus,
            records=args.records,
            average_length=args.average_length,
            seed=args.seed,
            mixed=args.mixed,
        )
    config = Path(args.config)
    if not config.exists():
        write_model_config(config.parent, seed=args.seed)
    reference_path = output / "reference.jsonl"
    if not reference_path.exists() or args.force:
        config_obj, model, records = _load_model_and_records(config, corpus)
        write_reference(records, model, reference_path, max_batch_frames=args.max_batch_frames)
    report_dir = output / "review"
    command = [
        sys.executable,
        "-m",
        "gestureqc",
        "verify",
        "--corpus",
        str(corpus),
        "--config",
        str(config),
        "--reference",
        str(reference_path),
        "--out",
        str(report_dir),
        "--batch-size-min",
        str(args.batch_size_min),
        "--batch-size-max",
        str(args.batch_size_max),
        "--max-batch-frames",
        str(args.max_batch_frames),
        "--shuffle-seed",
        str(args.seed),
    ]
    completed = subprocess.run(command, text=True, capture_output=True)
    if completed.returncode not in (0, 2):
        raise RuntimeError(completed.stderr or completed.stdout)
    summary_path = report_dir / "summary.json"
    report = json.loads(summary_path.read_text(encoding="utf-8"))
    resource = report["resource"]
    elapsed = float(resource["fp16_elapsed_seconds"])
    peak = float(resource["peak_rss_mib"])
    measured_records = int(report.get("result_count", args.records))
    resource_check = _resource_pass(measured_records, elapsed, peak)
    payload = {
        "corpus": str(corpus),
        "reference": str(reference_path),
        "summary": str(summary_path),
        "records": measured_records,
        "average_length": args.average_length,
        "mixed": args.mixed,
        "full_elapsed_seconds": resource["full_elapsed_seconds"],
        "fp16_elapsed_seconds": elapsed,
        "fp16_speedup_fraction": resource["fp16_speedup_fraction"],
        "peak_rss_mib": peak,
        "reference_comparison": report.get("comparison_to_full_precision_archive"),
        "precision_comparison": report.get("precision_comparison"),
        "batching_comparison": report.get("batching_comparison"),
        "length_isolation": report.get("length_isolation"),
        "resource_check": resource_check,
        "pass": bool(report.get("pass") and resource_check["pass"]),
    }
    (output / "benchmark_summary.json").write_text(
        json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    _json_print(payload)
    return 0 if payload["pass"] else 2


def _common_run_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--corpus", required=True)
    parser.add_argument("--config", default="model/model_config.json")
    parser.add_argument("--out", required=True)
    parser.add_argument("--reference")
    parser.add_argument("--batch-size", type=int, default=32)
    parser.add_argument("--batch-size-min", type=int, default=8)
    parser.add_argument("--batch-size-max", type=int, default=64)
    parser.add_argument("--max-batch-frames", type=int, default=32768)
    parser.add_argument("--shuffle-seed", type=int, default=-1)
    parser.add_argument("--bucket-by-length", action="store_true")
    parser.add_argument("--precision", choices=("full", "fp16"), default="full")
    parser.add_argument("--skip-weights-check", action="store_true")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="python -m gestureqc",
        description="Session-aware batch review for fixed-weight keypoint action clips",
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    init_model = subparsers.add_parser("init-model", help="write deterministic fixed weights")
    init_model.add_argument("--out", default="model")
    init_model.add_argument("--seed", type=int, default=20261211)
    init_model.add_argument("--hidden-dim", type=int, default=32)
    init_model.set_defaults(func=command_init_model)

    generate = subparsers.add_parser("generate", help="write a deterministic local corpus")
    generate.add_argument("--kind", choices=("sample", "benchmark"), default="sample")
    generate.add_argument("--out", required=True)
    generate.add_argument("--records", type=int, default=1500)
    generate.add_argument("--average-length", type=int, default=120)
    generate.add_argument("--mixed", action="store_true")
    generate.add_argument("--seed", type=int, default=20261211)
    generate.set_defaults(func=command_generate)

    reference = subparsers.add_parser("reference", help="write the single-clip full-precision archive")
    reference.add_argument("--corpus", required=True)
    reference.add_argument("--config", default="model/model_config.json")
    reference.add_argument("--out", required=True)
    reference.add_argument("--max-batch-frames", type=int, default=32768)
    reference.set_defaults(func=command_reference)

    run = subparsers.add_parser("run", help="run one selected precision path")
    _common_run_arguments(run)
    run.set_defaults(func=command_run)

    verify = subparsers.add_parser("verify", help="run full, half, batch and length-isolation audits")
    _common_run_arguments(verify)
    verify.set_defaults(func=command_verify)

    all_command = subparsers.add_parser("all", help="generate model/sample/reference and verify")
    all_command.add_argument("--root", default=".")
    all_command.add_argument("--seed", type=int, default=20261211)
    all_command.add_argument("--batch-size-min", type=int, default=8)
    all_command.add_argument("--batch-size-max", type=int, default=64)
    all_command.add_argument("--max-batch-frames", type=int, default=32768)
    all_command.add_argument("--force", action="store_true")
    all_command.set_defaults(func=command_all)

    benchmark = subparsers.add_parser("benchmark", help="run an isolated end-to-end resource audit")
    benchmark.add_argument("--corpus")
    benchmark.add_argument("--config", default="model/model_config.json")
    benchmark.add_argument("--out", required=True)
    benchmark.add_argument("--records", type=int, default=1500)
    benchmark.add_argument("--average-length", type=int, default=120)
    benchmark.add_argument("--mixed", action="store_true")
    benchmark.add_argument("--seed", type=int, default=20261211)
    benchmark.add_argument("--batch-size-min", type=int, default=8)
    benchmark.add_argument("--batch-size-max", type=int, default=64)
    benchmark.add_argument("--max-batch-frames", type=int, default=32768)
    benchmark.add_argument("--force", action="store_true")
    benchmark.set_defaults(func=command_benchmark)
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except (CorpusError, ModelConfigError, ValueError, OSError, RuntimeError) as exc:
        print(f"gestureqc: {exc}", file=sys.stderr)
        return 2
