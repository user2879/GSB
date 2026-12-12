#!/usr/bin/env python3
"""Split one canonical corpus into deterministic disjoint sub-batches."""

from __future__ import annotations

import argparse
import csv
import json
import sys
from pathlib import Path
from typing import Sequence


def split(corpus_dir: Path, out_base: Path, parts: int) -> list[dict[str, object]]:
    strains_path = corpus_dir / "strains.tsv"
    intervals_path = corpus_dir / "intervals.tsv"
    targets_path = corpus_dir / "targets.tsv"
    reference_path = corpus_dir / "reference.tsv"

    with strains_path.open("r", encoding="utf-8", newline="") as handle:
        strain_rows = list(csv.DictReader(handle, delimiter="\t"))
        strain_header = list(strain_rows[0].keys()) if strain_rows else []
    with intervals_path.open("r", encoding="utf-8", newline="") as handle:
        interval_reader = csv.DictReader(handle, delimiter="\t")
        interval_header = list(interval_reader.fieldnames or [])
        interval_rows = list(interval_reader)
    with reference_path.open("r", encoding="utf-8", newline="") as handle:
        reference_reader = csv.DictReader(handle, delimiter="\t")
        reference_header = list(reference_reader.fieldnames or [])
        reference_rows = list(reference_reader)

    ordered_ids = sorted(row["strain_id"] for row in strain_rows)
    assignment = {strain_id: index % parts for index, strain_id in enumerate(ordered_ids)}
    manifests: list[dict[str, object]] = []
    for part in range(parts):
        out = out_base / f"part-{part:02d}"
        out.mkdir(parents=True, exist_ok=True)
        targets_data = targets_path.read_bytes()
        (out / "targets.tsv").write_bytes(targets_data)
        selected_strains = [row for row in strain_rows
                            if assignment[row["strain_id"]] == part]
        selected_intervals = [row for row in interval_rows
                              if assignment[row["strain_id"]] == part]
        selected_reference = [row for row in reference_rows
                              if assignment[row["strain_id"]] == part]
        with (out / "strains.tsv").open("w", encoding="utf-8", newline="") as handle:
            writer = csv.DictWriter(handle, fieldnames=strain_header, delimiter="\t",
                                    lineterminator="\n")
            writer.writeheader()
            writer.writerows(selected_strains)
        with (out / "intervals.tsv").open("w", encoding="utf-8", newline="") as handle:
            writer = csv.DictWriter(handle, fieldnames=interval_header, delimiter="\t",
                                    lineterminator="\n")
            writer.writeheader()
            writer.writerows(selected_intervals)
        with (out / "reference.tsv").open("w", encoding="utf-8", newline="") as handle:
            writer = csv.DictWriter(handle, fieldnames=reference_header, delimiter="\t",
                                    lineterminator="\n")
            writer.writeheader()
            writer.writerows(selected_reference)
        manifest = {
            "schema": "strain_screen.split.v1",
            "source": str(corpus_dir),
            "part": part,
            "parts": parts,
            "strain_count": len(selected_strains),
            "interval_count": len(selected_intervals),
        }
        (out / "manifest.json").write_text(
            json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
        )
        manifests.append(manifest)
    return manifests


def main(argv: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--corpus", required=True)
    parser.add_argument("--out-base", required=True)
    parser.add_argument("--parts", type=int, default=2)
    args = parser.parse_args(argv)
    if args.parts < 2:
        parser.error("--parts must be at least 2")
    manifests = split(Path(args.corpus), Path(args.out_base), args.parts)
    print(
        "SPLIT_OK parts={parts} counts={counts}".format(
            parts=args.parts,
            counts=",".join(str(item["strain_count"]) for item in manifests),
        )
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))

