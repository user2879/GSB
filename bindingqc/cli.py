"""Command line interface for the deterministic binding-quality pipeline."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
import time
from typing import Any, Sequence

from .generate import write_benchmark_corpus, write_sample_corpus
from .model import ModelConfigError, MultiTaskBindingModel, load_config, write_model_config
from .pipeline import (
    compare_results_to_reference,
    gradient_norm,
    load_archive,
    load_model,
    run_pipeline,
    run_records,
    write_archive,
    write_reference,
)
from .schema import CorpusError, dedupe_records, iter_records, json_safe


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
    config = write_model_config(
        Path(args.out),
        seed=args.seed,
        feature_dim=args.feature_dim,
        hidden_dim=args.hidden_dim,
        defect_threshold=args.defect_threshold,
        abstain_threshold=args.abstain_threshold,
        logit_margin=args.logit_margin,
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
    config_path = _ensure_model(Path(args.config))
    config, model = load_model(config_path)
    out = Path(args.out)
    if args.kind == "sample":
        manifest = write_sample_corpus(out, model, seed=args.seed)
    else:
        manifest = write_benchmark_corpus(
            out,
            model,
            leaves=args.leaves,
            average_length=args.average_length,
            seed=args.seed,
            mixed=args.mixed,
        )
    _print(manifest)
    return 0


def command_reference(args: argparse.Namespace) -> int:
    manifest = write_reference(args.corpus, args.config, args.out)
    _print(manifest)
    return 0


def command_archive(args: argparse.Namespace) -> int:
    archive = write_archive(args.corpus, args.config, args.out, batch_size=args.batch_size)
    _print(
        {
            "archive": args.out,
            "unique_leaves": archive["counts"]["unique_leaves"],
            "gradient_norm": archive["gradient"]["gradient_norm"],
            "counts": archive["counts"],
        }
    )
    return 0


def _report_pass(report: dict[str, Any]) -> bool:
    comparison = report.get("comparison", {})
    mask = report.get("mask_audit", {})
    counts = report.get("counts", {})
    resource = report.get("resource", {})
    threshold_ok = True
    if comparison.get("reference_available"):
        threshold_ok = bool(
            comparison.get("decision_limit_pass")
            and comparison.get("confidence_limit_pass")
            and comparison.get("identity_correct")
        )
    mask_ok = bool(
        mask.get("non_effective_positions_counted") == 0
        and abs(float(mask.get("effective_position_coverage", 0.0)) - 1.0) <= 1e-12
        and mask.get("leaves_dropped") == 0
        and mask.get("truncated_positions") == 0
        and mask.get("substituted_positions") == 0
    )
    # Batch-assignment conflicts are surfaced as an explicit audit list; their
    # presence is reported, but the run still passes because the canonical leaf
    # keeps its declared batch and no leaf is silently misattributed.
    counts_ok = bool(
        counts.get("class_count_consistent")
        and counts.get("partition_total_matches_unique")
        and counts.get("duplicate_count_increment") == 0
        and counts.get("no_defect_or_abstain_counted_as_defect") == 0
    )
    resource_ok = bool(resource.get("any_allowed_combination_pass"))
    return bool(threshold_ok and mask_ok and counts_ok and resource_ok)


def _report_summary(report: dict[str, Any]) -> dict[str, Any]:
    return {
        "raw_rows": report.get("input", {}).get("raw_rows"),
        "unique_leaves": report.get("input", {}).get("unique_leaves"),
        "batch_size": report.get("input", {}).get("batch_size"),
        "batching": report.get("batching"),
        "comparison": report.get("comparison"),
        "mask_audit": report.get("mask_audit"),
        "counts": report.get("counts"),
        "no_defect_list_count": len(report.get("no_defect_list", [])),
        "abstain_list_count": len(report.get("abstain_list", [])),
        "gradient": report.get("gradient"),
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
    comparison = compare_results_to_reference(
        report["results"], load_archive(args.archive)
    )
    _print(comparison)
    return 0 if (
        comparison["decision_limit_pass"]
        and comparison["confidence_limit_pass"]
        and comparison["identity_correct"]
    ) else 2


def command_scale_check(args: argparse.Namespace) -> int:
    """Verify requirement 4: common weight scaling leaves every decision unchanged."""

    config, model = load_model(args.config)
    unique_records, dedupe_audit = dedupe_records(iter_records(args.corpus))
    baseline = run_records(unique_records, model, batch_size=args.batch_size)["results"]
    baseline_map = {row["record_key"]: row for row in baseline}
    factors = [float(value) for value in args.factors]
    checks: list[dict[str, Any]] = []
    overall_pass = True
    for factor in factors:
        scaled = model.scaled_copy(factor)
        scaled_results = run_records(unique_records, scaled, batch_size=args.batch_size)["results"]
        decision_mismatches = 0
        class_mismatches = 0
        max_prob_diff = 0.0
        for row in scaled_results:
            expected = baseline_map[row["record_key"]]
            if row["disposition"] != expected["disposition"]:
                decision_mismatches += 1
            if row["triggered_class_indices"] != expected["triggered_class_indices"]:
                class_mismatches += 1
            if row["probabilities"] and expected["probabilities"]:
                max_prob_diff = max(
                    max_prob_diff,
                    max(abs(a - b) for a, b in zip(row["probabilities"], expected["probabilities"])),
                )
        factor_pass = decision_mismatches == 0 and class_mismatches == 0
        overall_pass &= factor_pass
        checks.append(
            {
                "weight_scale_factor": factor,
                "decision_mismatch_count": decision_mismatches,
                "triggered_class_mismatch_count": class_mismatches,
                "max_class_probability_abs_diff_vs_unscaled": max_prob_diff,
                "invariant": factor_pass,
            }
        )
    payload = {
        "corpus": args.corpus,
        "factors": factors,
        "dedupe": dedupe_audit,
        "checks": checks,
        "all_factors_invariant": overall_pass,
    }
    if args.out:
        _write_json(Path(args.out), payload)
    _print(payload)
    return 0 if overall_pass else 2


def command_gradient(args: argparse.Namespace) -> int:
    config, model = load_model(args.config)
    unique_records, _ = dedupe_records(iter_records(args.corpus))
    norms = {}
    baseline = None
    relative_diffs = {}
    for batch_size in (8, 32, 64):
        info = gradient_norm(unique_records, model, batch_size=batch_size)
        norms[str(batch_size)] = info["gradient_norm"]
        if baseline is None:
            baseline = info["gradient_norm"]
        else:
            relative_diffs[str(batch_size)] = abs(info["gradient_norm"] - baseline) / max(abs(baseline), 1e-300)
    # Sample-weight rescaling invariance.
    rescaled = []
    for factor in (0.5, 2.0, 4.0):
        weighted = [
            LeafRecordScaled(record, factor) for record in unique_records
        ]
        info = gradient_norm(weighted, model, batch_size=32)
        rescaled.append(
            {
                "sample_weight_factor": factor,
                "gradient_norm": info["gradient_norm"],
                "relative_diff": abs(info["gradient_norm"] - baseline) / max(abs(baseline), 1e-300),
            }
        )
    payload = {
        "gradient_norm_by_batch_size": norms,
        "max_relative_diff_across_batches": max(relative_diffs.values(), default=0.0),
        "relative_limit": 1e-3,
        "sample_weight_rescale_checks": rescaled,
        "pass": max(relative_diffs.values(), default=0.0) <= 1e-3
        and all(item["relative_diff"] <= 1e-3 for item in rescaled),
    }
    _print(payload)
    return 0 if payload["pass"] else 2


def command_verify(args: argparse.Namespace) -> int:
    report = json.loads(Path(args.report).read_text(encoding="utf-8"))
    summary = _report_summary(report)
    _print(summary)
    return 0 if summary["pass"] else 2


def command_benchmark(args: argparse.Namespace) -> int:
    started = time.perf_counter()
    out = Path(args.out)
    config_path = Path(args.config)
    _ensure_model(config_path)
    corpus_manifest = write_benchmark_corpus(
        out,
        load_model(config_path)[1],
        leaves=args.leaves,
        average_length=args.average_length,
        seed=args.seed,
        mixed=args.mixed,
    )
    corpus_path = Path(corpus_manifest["corpus"]["path"])
    reference_path = out / (
        f"reference_mixed.jsonl" if args.mixed else f"reference_avg{args.average_length}.jsonl"
    )
    if args.force or not reference_path.exists():
        write_reference(corpus_path, config_path, reference_path)
    report_path = out / (
        f"report_mixed.json" if args.mixed else f"report_avg{args.average_length}.json"
    )
    child_summary_path = out / (
        f"summary_mixed.json" if args.mixed else f"summary_avg{args.average_length}.json"
    )
    command = [
        sys.executable,
        "-m",
        "bindingqc",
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
        "leaves": args.leaves,
        "target_average_length": args.average_length,
        "mixed_lengths": args.mixed,
        "actual_average_length": corpus_manifest["corpus"]["average_length"],
        "max_length": corpus_manifest["corpus"]["max_length"],
        "batch_size": args.batch_size,
        "wall_seconds_including_generation": time.perf_counter() - started,
    }
    _write_json(child_summary_path, summary)
    _print(summary)
    return 0 if summary["pass"] else 2


def command_all(args: argparse.Namespace) -> int:
    root = Path(args.root)
    model_dir = root / "model"
    config_path = model_dir / "model_config.json"
    _ensure_model(config_path, force=args.force)
    sample_dir = root / "data" / "sample"
    write_sample_corpus(sample_dir, load_model(config_path)[1], seed=args.seed)
    corpus_path = sample_dir / "corpus.jsonl"
    reference_path = sample_dir / "reference.jsonl"
    write_reference(corpus_path, config_path, reference_path)
    archive_path = root / "artifacts" / "sample_archive.json"
    write_archive(corpus_path, config_path, archive_path, batch_size=args.batch_size)
    report_path = root / "artifacts" / "sample_report.json"
    summary_path = root / "artifacts" / "sample_summary.json"
    report = run_pipeline(
        corpus_path,
        config_path,
        report_path,
        batch_size=args.batch_size,
        reference_path=reference_path,
    )
    summary = _report_summary(report)
    _write_json(summary_path, summary)
    _print(summary)
    return 0 if summary["pass"] else 2


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="bindingqc")
    subparsers = parser.add_subparsers(dest="command", required=True)

    init_model = subparsers.add_parser("init-model", help="write deterministic fixed weights")
    init_model.add_argument("--out", default="model")
    init_model.add_argument("--seed", type=int, default=20261211)
    init_model.add_argument("--feature-dim", type=int, default=6)
    init_model.add_argument("--hidden-dim", type=int, default=16)
    init_model.add_argument("--defect-threshold", type=float, default=0.5)
    init_model.add_argument("--abstain-threshold", type=float, default=0.35)
    init_model.add_argument("--logit-margin", type=float, default=0.8)
    init_model.set_defaults(func=command_init_model)

    generate = subparsers.add_parser("generate", help="write a local binding corpus")
    generate.add_argument("--kind", choices=("sample", "benchmark"), default="sample")
    generate.add_argument("--out", required=True)
    generate.add_argument("--config", default="model/model_config.json")
    generate.add_argument("--leaves", type=int, default=4000)
    generate.add_argument("--average-length", type=int, default=256)
    generate.add_argument("--seed", type=int, default=20261211)
    generate.add_argument("--mixed", action="store_true")
    generate.set_defaults(func=command_generate)

    reference = subparsers.add_parser("reference", help="single-record no-padding archive reference")
    reference.add_argument("--corpus", required=True)
    reference.add_argument("--config", default="model/model_config.json")
    reference.add_argument("--out", required=True)
    reference.set_defaults(func=command_reference)

    archive = subparsers.add_parser("archive", help="whole-batch archived statistics")
    archive.add_argument("--corpus", required=True)
    archive.add_argument("--config", default="model/model_config.json")
    archive.add_argument("--out", required=True)
    archive.add_argument("--batch-size", type=int, default=32)
    archive.set_defaults(func=command_archive)

    run = subparsers.add_parser("run", help="run streaming multi-task batch inference")
    run.add_argument("--corpus", required=True)
    run.add_argument("--config", default="model/model_config.json")
    run.add_argument("--reference")
    run.add_argument("--out", required=True)
    run.add_argument("--summary-out")
    run.add_argument("--batch-size", type=int, default=32)
    run.set_defaults(func=command_run)

    compare = subparsers.add_parser("compare", help="compare a report with an archive/reference")
    compare.add_argument("--report", required=True)
    compare.add_argument("--archive", required=True)
    compare.set_defaults(func=command_compare)

    scale_check = subparsers.add_parser("scale-check", help="weight scaling invariance check")
    scale_check.add_argument("--corpus", required=True)
    scale_check.add_argument("--config", default="model/model_config.json")
    scale_check.add_argument("--batch-size", type=int, default=32)
    scale_check.add_argument("--factors", type=float, nargs="+", default=[0.5, 1.0, 2.0, 4.0])
    scale_check.add_argument("--out")
    scale_check.set_defaults(func=command_scale_check)

    gradient = subparsers.add_parser("gradient", help="gradient norm across batch sizes")
    gradient.add_argument("--corpus", required=True)
    gradient.add_argument("--config", default="model/model_config.json")
    gradient.set_defaults(func=command_gradient)

    verify = subparsers.add_parser("verify", help="recheck an existing report")
    verify.add_argument("--report", required=True)
    verify.set_defaults(func=command_verify)

    benchmark = subparsers.add_parser("benchmark", help="full resource-band run in a child process")
    benchmark.add_argument("--out", required=True)
    benchmark.add_argument("--config", default="model/model_config.json")
    benchmark.add_argument("--leaves", type=int, default=4000)
    benchmark.add_argument("--average-length", type=int, default=256)
    benchmark.add_argument("--batch-size", type=int, default=32)
    benchmark.add_argument("--seed", type=int, default=20261211)
    benchmark.add_argument("--mixed", action="store_true")
    benchmark.add_argument("--force", action="store_true")
    benchmark.set_defaults(func=command_benchmark)

    all_parser = subparsers.add_parser("all", help="model, sample, reference, archive and report")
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


# Late import avoids a circular module dependency at package initialisation.
from .schema import LeafRecord as _LeafRecord  # noqa: E402

def LeafRecordScaled(record: _LeafRecord, factor: float) -> _LeafRecord:  # type: ignore[no-redef]
    return _LeafRecord(
        source_index=record.source_index,
        record_id=record.record_id,
        batch_id=record.batch_id,
        values=record.values,
        valid=record.valid,
        sample_weight=record.sample_weight * factor,
        occurrence=record.occurrence,
        key=record.key,
        raw=record.raw,
    )


if __name__ == "__main__":
    raise SystemExit(main())
