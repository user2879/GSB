from __future__ import annotations

import argparse
import json
import shutil
import sys
from pathlib import Path
from typing import Any

from .benchmark import run_benchmark
from .engine import BatchOptions, run_batch
from .errors import E_BATCH_TOO_LARGE, RootEmbedError
from .generate import generate_benchmark_set, generate_parity_set, generate_sample_set
from .io import atomic_write_json, read_json_file
from .verify import verify_state


def _add_run_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--corpus", required=True, help="JSONL corpus for this continuation batch")
    parser.add_argument("--config", "--model-config", dest="config", help="fixed PyTorch-style model config")
    parser.add_argument("--old-embeddings", "--archive", dest="old_embeddings", help="archived old embedding rows")
    parser.add_argument("--old-vocab", help="separate archived old vocabulary (preferred when the archive is .npy/.txt)")
    parser.add_argument("--vocab", "--vocab-file", dest="vocab", help="new-word list or final vocabulary")
    parser.add_argument("--word-counts", "--counts", dest="word_counts", help="independent per-word occurrence record")
    parser.add_argument("--state-in", dest="state_in", help="previous rootembed state for a later expansion")
    parser.add_argument("--out", "--output", dest="out", help="embedding state output (.npz, .pt, .json, .npy)")
    parser.add_argument("--report", help="per-sample report output (default: sibling of --out)")
    parser.add_argument(
        "--vocab-mode",
        choices=("auto", "full", "new", "append"),
        default="auto",
        help="whether --vocab is a final vocabulary or only newly appended entries",
    )
    parser.add_argument("--strict-word-counts", action="store_true")
    parser.add_argument("--no-limit-check", action="store_true", help="only for internal parity experiments")
    parser.add_argument("--max-samples", type=int, default=12000)
    parser.add_argument("--max-new-words", type=int, default=2000)
    parser.add_argument("--max-sequence-length", type=int, default=512)
    parser.add_argument("--tokenizer-mode", choices=("auto", "whitespace", "unicode", "char", "regex", "vocab_scan"))
    parser.add_argument("--json", action="store_true", help="print the machine-readable run result")


def _make_options(args: argparse.Namespace) -> BatchOptions:
    config: Any = args.config
    if args.tokenizer_mode and isinstance(config, str):
        value = read_json_file(config)
        if not isinstance(value, dict):
            raise RootEmbedError("E_INVALID_CONFIG", "model config must be an object")
        tokenizer = value.setdefault("tokenizer", {})
        if not isinstance(tokenizer, dict):
            tokenizer = {}
            value["tokenizer"] = tokenizer
        tokenizer["mode"] = args.tokenizer_mode
        config = value
    return BatchOptions(
        corpus=args.corpus,
        out=args.out,
        report=args.report,
        config=config,
        old_embeddings=args.old_embeddings,
        old_vocab=args.old_vocab,
        vocab=args.vocab,
        word_counts=args.word_counts,
        state_in=args.state_in,
        vocab_mode=args.vocab_mode,
        enforce_limits=not args.no_limit_check,
        max_samples=args.max_samples,
        max_new_words=args.max_new_words,
        max_sequence_length=args.max_sequence_length,
        strict_word_counts=args.strict_word_counts,
        write=True,
    )


def _print_result(value: dict[str, Any]) -> None:
    print(json.dumps(value, ensure_ascii=False, indent=2, sort_keys=True))


def _run_command(args: argparse.Namespace) -> int:
    result = run_batch(_make_options(args))
    payload = {
        "ok": True,
        "status": "OK",
        "state": None if result.state_path is None else str(result.state_path),
        "report": None if result.report_path is None else str(result.report_path),
        "manifest": None if result.manifest_path is None else str(result.manifest_path),
        "summary": result.report["summary"],
        "audit": result.report["audit"],
    }
    if args.json:
        _print_result(payload)
    else:
        summary = result.report["summary"]
        print(
            "rootembed: ok "
            f"raw={summary['raw_samples']} trained={summary['trained_samples']} "
            f"merged={summary['merged_samples']} missing_sequence={summary['missing_sequence_samples']} "
            f"new_words={summary['new_words_this_batch']} vocab={summary['final_vocab_size']}"
        )
        if result.state_path is not None:
            print(f"state: {result.state_path}")
        if result.report_path is not None:
            print(f"report: {result.report_path}")
    return 0


def _verify_command(args: argparse.Namespace) -> int:
    result = verify_state(
        args.state,
        archive_path=args.old_embeddings,
        report_path=args.report,
        state_b_path=args.state_b,
        old_vocab_path=args.old_vocab,
    )
    payload = result.as_dict()
    if args.output:
        atomic_write_json(args.output, payload)
    _print_result(payload)
    return 0 if result.ok else 1


def _generate_command(args: argparse.Namespace) -> int:
    if args.kind == "sample":
        result = generate_sample_set(args.out)
    elif args.kind == "benchmark":
        result = generate_benchmark_set(
            args.out,
            samples=args.samples,
            length=args.length,
            old_vocab_size=args.old_vocab_size,
            new_word_count=args.new_words,
            dim=args.dim,
            seed=args.seed,
        )
    else:
        result = generate_parity_set(
            args.out,
            samples_per_stage=args.samples_per_stage,
            length=args.length,
            old_vocab_size=args.old_vocab_size,
            new_a_count=args.new_a,
            new_b_count=args.new_b,
            dim=args.dim,
            seed=args.seed,
        )
    _print_result({"ok": True, **result})
    return 0


def _parity_command(args: argparse.Namespace) -> int:
    sample_dir = Path(args.sample_root)
    manifest_path = sample_dir / "manifest.json"
    if not manifest_path.exists():
        generate_sample_set(args.sample_root)
    else:
        read_json_file(manifest_path)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    project_root = sample_dir.parent.parent
    model_config = args.model_config or str(project_root / "model" / "model_config.json")
    archive = args.archive or str(project_root / "model" / "old_embeddings.npz")
    one_state = out / "one_shot.npz"
    one_report = out / "one_shot.report.json"
    counts_path = sample_dir / "word_counts.json"
    counts_arg = str(counts_path) if counts_path.exists() else None
    one = run_batch(
        BatchOptions(
            corpus=str(sample_dir / "corpus_all.jsonl"),
            config=model_config,
            old_embeddings=archive,
            vocab=str(sample_dir / "vocab_final.json"),
            word_counts=counts_arg,
            out=str(one_state),
            report=str(one_report),
            enforce_limits=not args.no_limit_check,
            write=True,
        )
    )
    first_state = out / "stage_a.npz"
    first = run_batch(
        BatchOptions(
            corpus=str(sample_dir / "corpus_a.jsonl"),
            config=model_config,
            old_embeddings=archive,
            vocab=str(sample_dir / "vocab_after_stage_a.json"),
            out=str(first_state),
            report=str(out / "stage_a.report.json"),
            enforce_limits=not args.no_limit_check,
            write=True,
        )
    )
    second_state = out / "stage_b.npz"
    second = run_batch(
        BatchOptions(
            corpus=str(sample_dir / "corpus_b.jsonl"),
            config=model_config,
            old_embeddings=archive,
            vocab=str(sample_dir / "vocab_final.json"),
            state_in=str(first_state),
            out=str(second_state),
            report=str(out / "stage_b.report.json"),
            enforce_limits=not args.no_limit_check,
            write=True,
        )
    )
    verification = verify_state(
        one_state,
        archive_path=archive,
        report_path=one_report,
        state_b_path=second_state,
    )
    payload = {
        "ok": verification.ok,
        "one_shot": {"state": str(one_state), "summary": one.report["summary"]},
        "two_stage": {
            "stage_a": {"state": str(first_state), "summary": first.report["summary"]},
            "stage_b": {"state": str(second_state), "summary": second.report["summary"]},
        },
        "verification": verification.as_dict(),
    }
    atomic_write_json(out / "parity.json", payload)
    _print_result(payload)
    return 0 if verification.ok else 1


def _benchmark_command(args: argparse.Namespace) -> int:
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    data_dir = Path(args.data_dir) if args.data_dir else out / "data"
    corpus = data_dir / "corpus_full.jsonl"
    if not corpus.exists() or args.regenerate:
        generated = generate_benchmark_set(
            data_dir,
            samples=args.samples,
            length=args.length,
            old_vocab_size=args.old_vocab_size,
            new_word_count=args.new_words,
            dim=args.dim,
            seed=args.seed,
        )
    else:
        manifest = read_json_file(data_dir / "manifest.json")
        generated = {
            "model_config": str(data_dir / "model" / "model_config.json"),
            "archive": str(data_dir / "model" / "old_embeddings.npz"),
            "corpus": str(corpus),
            "vocab_final": str(data_dir / "vocab_final.json"),
            "word_counts": str(data_dir / "word_counts.json"),
            "manifest": manifest,
        }
    summary = run_benchmark(
        corpus=generated["corpus"],
        config=generated["model_config"],
        archive=generated["archive"],
        vocab=generated["vocab_final"],
        word_counts=generated.get("word_counts"),
        out_dir=str(out),
        samples=args.samples,
    )
    verification = verify_state(
        out / "embeddings.npz",
        archive_path=generated["archive"],
        report_path=out / "report.json",
    )
    summary["verification_ok"] = verification.ok
    summary["verification"] = verification.as_dict()
    summary["ok"] = bool(summary["ok"] and verification.ok)
    atomic_write_json(out / "summary.json", summary)
    if args.cleanup_data:
        shutil.rmtree(data_dir, ignore_errors=True)
    _print_result(summary)
    return 0 if summary["ok"] else 1


def _inspect_command(args: argparse.Namespace) -> int:
    from .io import load_state

    state = load_state(args.state)
    payload = {
        "ok": True,
        "vocab_size": len(state.vocab),
        "old_vocab_size": state.old_vocab_size,
        "new_vocab_size": state.new_vocab_size,
        "embedding_dim": state.dim,
        "dtype": str(state.embeddings.dtype),
        "history_samples": len(state.history),
        "old_rows_finite": bool(__import__("numpy").all(__import__("numpy").isfinite(state.embeddings[: state.old_vocab_size]))),
        "config_fingerprint": state.config_fingerprint,
        "last_batch": state.metadata.get("last_batch"),
    }
    _print_result(payload)
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="rootembed", description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)

    run_parser = subparsers.add_parser("run", aliases=["extend", "continue"], help="run one transactional continuation batch")
    _add_run_arguments(run_parser)
    run_parser.set_defaults(func=_run_command)

    verify_parser = subparsers.add_parser("verify", help="verify a state/report against the archive and optionally another state")
    verify_parser.add_argument("--state", required=True)
    verify_parser.add_argument("--old-embeddings", "--archive", dest="old_embeddings")
    verify_parser.add_argument("--old-vocab")
    verify_parser.add_argument("--report")
    verify_parser.add_argument("--state-b", help="second path for one-shot/two-stage parity verification")
    verify_parser.add_argument("--output", help="write the verification result as JSON")
    verify_parser.set_defaults(func=_verify_command)

    gen_parser = subparsers.add_parser("generate", help="generate deterministic sample or benchmark assets")
    gen_parser.add_argument("kind", choices=("sample", "benchmark", "parity"))
    gen_parser.add_argument("--out", required=True)
    gen_parser.add_argument("--samples", type=int, default=12000)
    gen_parser.add_argument("--length", type=int, default=512)
    gen_parser.add_argument("--old-vocab-size", type=int, default=3000)
    gen_parser.add_argument("--new-words", type=int, default=2000)
    gen_parser.add_argument("--dim", type=int, default=64)
    gen_parser.add_argument("--seed", type=int, default=20261211)
    gen_parser.add_argument("--samples-per-stage", type=int, default=1500)
    gen_parser.add_argument("--new-a", type=int, default=500)
    gen_parser.add_argument("--new-b", type=int, default=500)
    gen_parser.set_defaults(func=_generate_command)

    parity_parser = subparsers.add_parser("parity", help="compare one-shot and two-stage vocabulary expansion")
    parity_parser.add_argument("--sample-root", default="data/sample")
    parity_parser.add_argument("--model-config")
    parity_parser.add_argument("--archive")
    parity_parser.add_argument("--out", default="artifacts/parity")
    parity_parser.add_argument("--no-limit-check", action="store_true")
    parity_parser.set_defaults(func=_parity_command)

    bench_parser = subparsers.add_parser("benchmark", help="measure full-scale wall time and peak RSS in a child process")
    bench_parser.add_argument("--out", default="artifacts/bench_full")
    bench_parser.add_argument("--data-dir")
    bench_parser.add_argument("--samples", type=int, default=12000)
    bench_parser.add_argument("--length", type=int, default=512)
    bench_parser.add_argument("--old-vocab-size", type=int, default=3000)
    bench_parser.add_argument("--new-words", type=int, default=2000)
    bench_parser.add_argument("--dim", type=int, default=64)
    bench_parser.add_argument("--seed", type=int, default=20261211)
    bench_parser.add_argument("--regenerate", action="store_true")
    bench_parser.add_argument("--cleanup-data", action="store_true")
    bench_parser.set_defaults(func=_benchmark_command)

    inspect_parser = subparsers.add_parser("inspect", help="summarize a continuation state")
    inspect_parser.add_argument("--state", required=True)
    inspect_parser.set_defaults(func=_inspect_command)

    all_parser = subparsers.add_parser("all", help="generate the sample set and run one-shot/two-stage parity")
    all_parser.add_argument("--root", default=".")
    all_parser.add_argument("--sample-root", default="data/sample")
    all_parser.add_argument("--out", default="artifacts/parity")
    all_parser.set_defaults(func=_all_command)
    return parser


def _all_command(args: argparse.Namespace) -> int:
    generate_sample_set(args.root)
    parity_args = argparse.Namespace(
        sample_root=args.sample_root,
        out=args.out,
        model_config=None,
        archive=None,
        no_limit_check=False,
    )
    return _parity_command(parity_args)


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except RootEmbedError as error:
        payload = {"ok": False, "status": "REJECTED" if error.code == E_BATCH_TOO_LARGE else "ERROR", "error": error.as_dict()}
        print(json.dumps(payload, ensure_ascii=False, indent=2, sort_keys=True), file=sys.stderr)
        return 3 if error.code == E_BATCH_TOO_LARGE else 2
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
