#!/usr/bin/env python3
"""Deterministic corpus generator for the fold-recode archive kernel.

The generator is intentionally independent of the C++ implementation: it
writes raw little-endian payloads, a manifest, and a one-shot reference payload
built by a separate Python mapping path.  NumPy is used when available for
speed; a pure-Python fallback keeps the generator usable on a bare Python 3.
"""
from __future__ import annotations

import argparse
import json
import os
import random
from pathlib import Path

try:
    import numpy as np
except Exception:  # pragma: no cover - fallback is exercised on bare hosts
    np = None


WIDTHS = (1, 2, 4)
MAPPING_KINDS = ("identity", "permutation", "empty", "many_to_one", "partial")


def _rng(seed: int) -> random.Random:
    return random.Random(seed)


def _dictionary_size(width: int) -> int:
    return {1: 256, 2: 65536, 4: 4096}[width]


def _make_mapping(kind: str, width: int, dict_size: int, data_seed: int,
                  base: int = 0):
    rng = _rng(data_seed ^ 0x9E3779B97F4A7C15)
    codes = [base + i for i in range(dict_size)]
    if kind == "empty":
        return codes, []
    if kind == "identity":
        return codes, [[c, c] for c in codes]
    if kind == "permutation":
        targets = list(range(dict_size))
        rng.shuffle(targets)
        return codes, [[codes[i], base + targets[i]] for i in range(dict_size)]
    if kind == "many_to_one":
        n_targets = max(2, min(16, dict_size // 8 or 2))
        targets = [base + (i % n_targets) for i in range(dict_size)]
        return codes, [[codes[i], targets[i]] for i in range(dict_size)]
    if kind == "partial":
        # Cover roughly 80%, leaving a deterministic tail unmapped.  Data below
        # deliberately samples the uncovered codes.
        covered = max(1, (dict_size * 4) // 5)
        targets = [base + i for i in range(dict_size)]
        rng.shuffle(targets)
        return codes, [[codes[i], targets[i]] for i in range(covered)]
    raise ValueError(kind)


def _generate_codes(length: int, width: int, dict_codes, mapping, kind: str,
                    seed: int):
    lo = dict_codes[0]
    hi = dict_codes[-1]
    mapped = {old for old, _ in mapping}
    missing = [c for c in dict_codes if c not in mapped]
    if np is not None:
        rng = np.random.default_rng(seed)
        arr = rng.integers(lo, hi + 1, size=length, dtype=np.uint32)
        if missing:
            # Guarantee a sizeable, deterministic unmapped population.
            step = max(97, length // 37)
            for pos in range(0, length, step):
                arr[pos] = missing[(pos // step) % len(missing)]
        return arr
    rng = _rng(seed)
    arr = [rng.randint(lo, hi) for _ in range(length)]
    if missing:
        step = max(97, length // 37)
        for pos in range(0, length, step):
            arr[pos] = missing[(pos // step) % len(missing)]
    return arr


def _reference_codes(arr, mapping):
    mapping = dict(mapping)
    if np is not None:
        uniq, inv = np.unique(arr, return_inverse=True)
        vals = np.array([mapping.get(int(c), int(c)) for c in uniq], dtype=np.uint32)
        return vals[inv]
    return [mapping.get(int(c), int(c)) for c in arr]


def _pack(arr, width: int) -> bytes:
    if np is not None:
        dtype = {1: np.uint8, 2: np.uint16, 4: np.uint32}[width]
        return arr.astype(dtype, copy=False).tobytes()
    if width == 1:
        return bytes(int(c) & 0xFF for c in arr)
    if width == 2:
        out = bytearray(2 * len(arr))
        for i, c in enumerate(arr):
            v = int(c) & 0xFFFF
            out[2 * i] = v & 0xFF
            out[2 * i + 1] = (v >> 8) & 0xFF
        return bytes(out)
    out = bytearray(4 * len(arr))
    for i, c in enumerate(arr):
        v = int(c) & 0xFFFFFFFF
        out[4 * i:4 * i + 4] = v.to_bytes(4, "little")
    return bytes(out)


def make_column(directory: Path, column_id: str, length: int, width: int,
                kind: str, seed: int, base: int = 0, name: str | None = None,
                compact: bool = True):
    directory.mkdir(parents=True, exist_ok=True)
    name = name or column_id
    dict_codes, mapping = _make_mapping(kind, width, _dictionary_size(width), seed, base)
    arr = _generate_codes(length, width, dict_codes, mapping, kind, seed)
    ref = _reference_codes(arr, mapping)
    data_name = f"{name}.bin"
    ref_name = f"{name}.expected.bin"
    (directory / data_name).write_bytes(_pack(arr, width))
    (directory / ref_name).write_bytes(_pack(ref, width))
    mapping_json = mapping
    dictionary_json = dict_codes
    if compact:
        dictionary_json = {"first": dict_codes[0], "count": len(dict_codes)}
        if not mapping:
            mapping_json = []
        elif all(old == mapping[0][0] + i for i, (old, _) in enumerate(mapping)):
            first = mapping[0][0]
            targets = [None] * len(mapping)
            for old, target in mapping:
                targets[old - first] = target
            mapping_json = {"base": first, "targets": targets}
    return {
        "id": column_id,
        "length": length,
        "width": width,
        "dictionary": dictionary_json,
        "mapping": mapping_json,
        "data": data_name,
        "reference": ref_name,
        "mapping_kind": kind,
        "expected_status": {
            "empty": "EMPTY_MAP",
            "partial": "CONTAINS_UNMAPPED",
        }.get(kind, "ALL_CONSISTENT"),
    }


def write_manifest(directory: Path, columns, name: str = "batch.json"):
    directory.mkdir(parents=True, exist_ok=True)
    payload = {
        "format": "fold-recode-batch",
        "version": 1,
        "columns": columns,
    }
    path = directory / name
    path.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n")
    return path


def generate_single(root: Path):
    lengths = (100_000, 500_000, 1_000_000, 2_000_000, 4_000_000)
    kinds = MAPPING_KINDS
    seed = 20261211
    for wi, width in enumerate(WIDTHS):
        for li, length in enumerate(lengths):
            kind = kinds[(wi * 2 + li) % len(kinds)]
            # The canonical 4M/4B performance case must be a full permutation
            # so every position is mapped and the direct-table path is used.
            if width == 4 and length == 4_000_000:
                kind = "permutation"
            if width == 2 and length == 4_000_000:
                kind = "permutation"
            if width == 1 and length == 4_000_000:
                kind = "permutation"
            d = root / "single" / f"w{width}_l{length}"
            col = make_column(d, f"w{width}_l{length}", length, width, kind,
                              seed + wi * 1000 + li, name="data")
            write_manifest(d, [col])


def generate_batch(root: Path, count: int = 16):
    d = root / "batch"
    d.mkdir(parents=True, exist_ok=True)
    lengths = [4_000_000, 3_500_000, 3_000_000, 2_500_000, 2_000_000,
               1_500_000, 1_000_000, 800_000, 600_000, 500_000,
               400_000, 300_000, 200_000, 150_000, 120_000, 100_000,
               4_000_000, 2_000_000, 1_000_000, 500_000, 250_000, 100_000,
               3_000_000, 1_000_000]
    widths = [4, 4, 4, 4, 2, 2, 2, 2, 1, 1, 1, 1, 4, 2, 1, 4, 2, 1, 4, 2, 1, 4, 2, 1]
    kinds = list(MAPPING_KINDS)
    columns = []
    for i in range(count):
        width = widths[i % len(widths)]
        length = lengths[i % len(lengths)]
        kind = kinds[i % len(kinds)]
        if i == 0:
            kind = "permutation"
        columns.append(make_column(d, f"col{i:02d}", length, width, kind,
                                   20261212 + i, name=f"col{i:02d}"))
    write_manifest(d, columns)


def generate_wide_span(root: Path):
    """A correctness-only 4-byte map whose keys span the full 32-bit space."""
    d = root / "wide_span"
    d.mkdir(parents=True, exist_ok=True)
    base = 3_000_000_000
    dict_codes = [base + i for i in range(12)] + [4_294_967_000]
    mapping = [[dict_codes[i], i * 3 + 1] for i in range(len(dict_codes) - 1)]
    # Leave the last old code uncovered.
    if np is not None:
        arr = np.random.default_rng(99).integers(0, len(dict_codes),
                                                  size=250_000, dtype=np.uint32)
        arr = np.array([dict_codes[int(x) % len(dict_codes)] for x in arr],
                       dtype=np.uint32)
        for pos in range(0, len(arr), 997):
            arr[pos] = dict_codes[-1]
    else:
        rng = random.Random(99)
        arr = [dict_codes[rng.randrange(len(dict_codes))] for _ in range(250_000)]
        for pos in range(0, len(arr), 997):
            arr[pos] = dict_codes[-1]
    ref = _reference_codes(arr, mapping)
    (d / "data.bin").write_bytes(_pack(arr, 4))
    (d / "data.expected.bin").write_bytes(_pack(ref, 4))
    col = {
        "id": "wide_span",
        "length": len(arr),
        "width": 4,
        "dictionary": dict_codes,
        "mapping": mapping,
        "data": "data.bin",
        "reference": "data.expected.bin",
        "mapping_kind": "partial",
        "expected_status": "CONTAINS_UNMAPPED",
    }
    write_manifest(d, [col])


def generate_errors(root: Path):
    good = make_column(root / "errors" / "good", "good", 100_000, 2, "permutation",
                       7001, name="good", compact=False)
    write_manifest(root / "errors" / "good", [good])
    shared_good = dict(good)
    shared_good["data"] = "../good/good.bin"
    shared_good["reference"] = "../good/good.expected.bin"
    # Header mismatch: declared data_bytes is shorter than length*width.
    bad = dict(shared_good)
    bad["id"] = "header_bad"
    bad["data_bytes"] = 100_000
    write_manifest(root / "errors" / "header_mismatch", [shared_good, bad])
    # Map entry missing: mapping old code is not in the dictionary.
    bad2 = dict(shared_good)
    bad2["id"] = "map_bad"
    bad2["mapping"] = [list(x) for x in good["mapping"]] + [[999999, 7]]
    write_manifest(root / "errors" / "map_entry_missing", [shared_good, bad2])
    # Data/dictionary mismatch: data contains a code outside the dictionary.
    d = root / "errors" / "data_mismatch"
    d.mkdir(parents=True, exist_ok=True)
    arr = bytearray((d / ".." / "good" / "good.bin").read_bytes())
    # Flip the low byte of the last 16-bit element to an out-of-dictionary code.
    arr[-2:] = (65000).to_bytes(2, "little")
    (d / "bad.bin").write_bytes(bytes(arr))
    (d / "bad.expected.bin").write_bytes(bytes(arr))
    bad3 = dict(shared_good)
    bad3["id"] = "data_bad"
    bad3["data"] = "bad.bin"
    bad3["reference"] = "bad.expected.bin"
    bad3["dictionary"] = {"first": 0, "count": 65000}
    write_manifest(d, [shared_good, bad3])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="runtime/acceptance/corpus")
    ap.add_argument("--batch-columns", type=int, default=16)
    args = ap.parse_args()
    root = Path(args.out)
    root.mkdir(parents=True, exist_ok=True)
    generate_single(root)
    generate_batch(root, args.batch_columns)
    generate_wide_span(root)
    generate_errors(root)
    print(f"corpus written to {root}")


if __name__ == "__main__":
    main()
