#!/usr/bin/env python3
"""Independent verifier for the BLDBATCH / BLDSOL01 contract.

Reads the input batch and the solver outputs with NumPy float64, recomputes
each model's own weighted two-norm relative residual, checks record ordering
and the solved/unsolvable contract, and optionally checks known-truth vectors
and the generator's expected status sidecar.

Exit code is 0 only when every check passes.
"""

import argparse
import json
import struct
import sys

import numpy as np

BATCH_MAGIC = b"BLDBATCH"
SOL_MAGIC = b"BLDSOL01"
U32 = struct.Struct("<I")
U16 = struct.Struct("<H")
I32 = struct.Struct("<i")
F64 = struct.Struct("<d")


class Reader:
    def __init__(self, path):
        self.f = open(path, "rb")

    def read(self, n):
        data = self.f.read(n)
        if len(data) != n:
            raise EOFError(f"short read: wanted {n}, got {len(data)}")
        return data

    def u32(self):
        return U32.unpack(self.read(4))[0]

    def u16(self):
        return U16.unpack(self.read(2))[0]

    def i32(self):
        return I32.unpack(self.read(4))[0]

    def f64(self):
        return F64.unpack(self.read(8))[0]

    def close(self):
        self.f.close()


def read_batch_header(r):
    magic = r.read(8)
    if magic != BATCH_MAGIC:
        raise ValueError(f"bad batch magic: {magic!r}")
    version = r.u32()
    count = r.u32()
    header_size = r.u32()
    flags = r.u32()
    r.read(8)  # reserved
    if version != 1 or header_size != 32:
        raise ValueError(f"unsupported batch header version={version} size={header_size}")
    return count


def iter_batch(path):
    """Yield parsed model dicts in file order without loading the whole file."""
    r = Reader(path)
    try:
        count = read_batch_header(r)
        for index in range(count):
            header = r.read(40)
            (record_size, id_len, n) = struct.unpack_from("<III", header, 0)
            h = header[12] | (header[13] << 8)
            weight_kind = header[14]
            layout = header[15]
            baseline = struct.unpack_from("<d", header, 16)[0]
            coef_count = struct.unpack_from("<I", header, 24)[0]
            weight_count = struct.unpack_from("<I", header, 28)[0]
            payload_len = record_size - 40
            payload = r.read(payload_len)
            off = 0
            model_id = payload[off:off + id_len].decode("utf-8", errors="replace")
            off += id_len
            node_ids = np.frombuffer(payload, dtype="<i8", count=n, offset=off).copy()
            off += n * 8
            stride = 2 * h + 1
            coefficients = np.frombuffer(
                payload, dtype="<f8", count=coef_count, offset=off).reshape(n, stride).copy()
            off += coef_count * 8
            rhs = np.frombuffer(payload, dtype="<f8", count=n, offset=off).copy()
            off += n * 8
            weights = None
            if weight_count == n:
                weights = np.frombuffer(payload, dtype="<f8", count=n, offset=off).copy()
                off += n * 8
            if off != payload_len:
                raise ValueError(f"model {index}: payload offset {off} != {payload_len}")
            yield {
                "index": index, "id": model_id, "n": n, "h": h,
                "weight_kind": weight_kind, "baseline": baseline,
                "node_ids": node_ids, "A": coefficients, "b": rhs, "w": weights,
            }
    finally:
        r.close()


def read_solutions(path):
    r = Reader(path)
    try:
        magic = r.read(8)
        if magic != SOL_MAGIC:
            raise ValueError(f"bad solution magic: {magic!r}")
        version = r.u32()
        count = r.u32()
        if version != 1:
            raise ValueError(f"unsupported solution version {version}")
        records = []
        for _ in range(count):
            index = r.u32()
            id_len = r.u32()
            n = r.u32()
            status = r.i32()
            residual = r.f64()
            model_id = r.read(id_len).decode("utf-8", errors="replace")
            x = None
            if status == 0:
                x = np.frombuffer(r.read(n * 8), dtype="<f8").copy()
            records.append({
                "index": index, "id": model_id, "n": n, "status": status,
                "residual": residual, "x": x,
            })
        return count, records
    finally:
        r.close()


def band_relative_residual(model, x):
    n = model["n"]
    h = model["h"]
    stride = 2 * h + 1
    a = model["A"]
    r = model["b"].astype(np.float64, copy=True)
    for k in range(stride):
        j = np.arange(n, dtype=np.int64) - h + k
        valid = (j >= 0) & (j < n)
        rows = np.nonzero(valid)[0]
        cols = j[valid]
        r[rows] -= a[rows, k].astype(np.float64) * x[cols].astype(np.float64)
    w = model["w"] if model["weight_kind"] == 1 and model["w"] is not None else None
    if w is not None:
        wr = w.astype(np.float64) * r
        wb = w.astype(np.float64) * model["b"].astype(np.float64)
        denominator = model["baseline"]
        if not (np.isfinite(denominator) and denominator > 0.0):
            denominator = float(np.sqrt(np.sum(wb * wb)))
    else:
        wr = r
        denominator = model["baseline"]
        if not (np.isfinite(denominator) and denominator > 0.0):
            denominator = float(np.sqrt(np.sum(model["b"].astype(np.float64) ** 2)))
    numerator = float(np.sqrt(np.sum(wr * wr)))
    return numerator / denominator, numerator, denominator


def read_truth_segment(path, offset, count):
    with open(path, "rb") as f:
        f.seek(offset)
        raw = f.read(count * 8)
    return np.frombuffer(raw, dtype="<f8").copy()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("batch")
    ap.add_argument("--solutions", required=True)
    ap.add_argument("--report", required=True)
    ap.add_argument("--expected", default=None)
    ap.add_argument("--limit", type=float, default=1e-10)
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()

    report = json.load(open(args.report, encoding="utf-8"))
    report_models = {m["index"]: m for m in report["models"]}
    expected = None
    if args.expected:
        expected = json.load(open(args.expected, encoding="utf-8"))
        expected_models = {m["index"]: m for m in expected["models"]}
        truth_file = expected.get("truth_file")
    else:
        expected_models = {}
        truth_file = None

    sol_count, sols = read_solutions(args.solutions)
    if sol_count != report["model_count"]:
        print(f"VERIFY_FAIL solution count {sol_count} != report {report['model_count']}")
        return 1

    failures = []
    solved_checked = 0
    max_rel = 0.0
    worst = None
    max_truth_err = 0.0
    truth_checked = 0
    status_seen = {}

    for model in iter_batch(args.batch):
        i = model["index"]
        if i >= len(sols) or sols[i]["index"] != i:
            failures.append(f"index {i}: solution record order/index mismatch")
            continue
        sol = sols[i]
        rep = report_models.get(i)
        exp = expected_models.get(i)
        status_seen[sol["status"]] = status_seen.get(sol["status"], 0) + 1

        if sol["id"] != model["id"]:
            failures.append(f"index {i}: id mismatch sol={sol['id']!r} batch={model['id']!r}")
        if sol["n"] != model["n"]:
            failures.append(f"index {i}: n mismatch sol={sol['n']} batch={model['n']}")
        if rep is None:
            failures.append(f"index {i}: missing report entry")
            continue
        if rep["status"] != {0: "SOLVED", 1: "UNSTABLE_PIVOT", 2: "SINGULAR",
                             3: "UNSTABLE_RESIDUAL", 4: "INVALID_MODEL"}[sol["status"]]:
            failures.append(f"index {i}: report status {rep['status']} != solution status {sol['status']}")

        is_solved = sol["status"] == 0
        if is_solved:
            solved_checked += 1
            if sol["x"] is None or len(sol["x"]) != model["n"]:
                failures.append(f"index {i} ({model['id']}): solved record missing vector")
                continue
            rel, abs_res, den = band_relative_residual(model, sol["x"])
            if not np.isfinite(rel) or rel > args.limit:
                failures.append(
                    f"index {i} ({model['id']} h={model['h']} n={model['n']}): "
                    f"numpy relative residual {rel:.3e} > {args.limit:.0e}")
            if rel > max_rel:
                max_rel = rel
                worst = (i, model["id"], model["h"], model["n"], rel)
            cpp_res = sol["residual"]
            if np.isfinite(cpp_res) and abs(cpp_res - rel) > 1e-12 + 1e-6 * max(rel, 1e-30):
                failures.append(
                    f"index {i}: reported residual {cpp_res:.17g} disagrees with numpy {rel:.17g}")
            if exp is not None and exp.get("expect") != "solved":
                failures.append(f"index {i}: expected unsolvable but solver produced a vector")
            if truth_file and exp is not None and exp.get("truth_count", 0) > 0:
                x_true = read_truth_segment(truth_file, exp["truth_offset_bytes"],
                                            exp["truth_count"])
                denom_t = max(1.0, float(np.max(np.abs(x_true))))
                terr = float(np.max(np.abs(sol["x"] - x_true))) / denom_t
                max_truth_err = max(max_truth_err, terr)
                truth_checked += 1
                tol = float(exp.get("truth_tol", 1e-9))
                if terr > tol:
                    failures.append(
                        f"index {i} ({model['id']}): truth relative error {terr:.3e} > {tol:.0e}")
            if args.verbose:
                print(f"  [{i:4d}] {model['id']:24s} SOLVED h={model['h']} n={model['n']} "
                      f"rel_np={rel:.6e} rel_cpp={cpp_res:.6e}")
        else:
            if sol["x"] is not None:
                failures.append(f"index {i} ({model['id']}): unsolved record carries a vector")
            if exp is not None and exp.get("expect") == "solved":
                failures.append(
                    f"index {i} ({model['id']}): expected solved but status={sol['status']}")
            if args.verbose:
                print(f"  [{i:4d}] {model['id']:24s} status={sol['status']} "
                      f"residual={sol['residual']:.6e}")

    # Ensure solution records are strictly ordered and complete.
    for i, sol in enumerate(sols):
        if sol["index"] != i:
            failures.append(f"solution record {i} has input_index {sol['index']}")
            break

    print(f"VERIFY batch={args.batch} models={sol_count} solved={solved_checked} "
          f"status_counts={status_seen}")
    print(f"VERIFY max_numpy_relative_residual={max_rel:.6e} "
          f"worst={worst}")
    if truth_checked:
        print(f"VERIFY truth_vectors_checked={truth_checked} max_truth_relative_error={max_truth_err:.6e}")
    if failures:
        print(f"VERIFY_FAIL {len(failures)} issue(s):")
        for item in failures[:80]:
            print("  - " + item)
        if len(failures) > 80:
            print(f"  ... and {len(failures) - 80} more")
        return 1
    print("VERIFY_OK all residual/order/status/truth checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
