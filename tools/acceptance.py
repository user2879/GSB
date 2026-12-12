#!/usr/bin/env python3
"""End-to-end acceptance checks for the SpecimenField/1 validator."""

from __future__ import annotations

import argparse
import array
import csv
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path


CATEGORY_NAMES = [
    "none",
    "truncated",
    "overlong",
    "surrogate",
    "orphan_continuation",
    "invalid_continuation",
    "invalid_lead",
    "out_of_range",
]
BOUNDARY_NAMES = ["normal", "empty", "single_byte", "bom_prefixed", "partial", "missing"]
VERDICT_NAMES = ["invalid", "valid", "unfinished"]
STATUS_NAMES = ["complete", "unfinished_tail"]


class AcceptanceError(RuntimeError):
    pass


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AcceptanceError(message)


def run(command: list[str], cwd: Path, capture: bool = True) -> subprocess.CompletedProcess:
    result = subprocess.run(
        command,
        cwd=cwd,
        check=False,
        text=True,
        stdout=subprocess.PIPE if capture else None,
        stderr=subprocess.PIPE if capture else None,
    )
    if result.returncode != 0:
        detail = ""
        if capture:
            detail = f"\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}"
        raise AcceptanceError(f"command failed ({result.returncode}): {' '.join(command)}{detail}")
    return result


def read_varint(data: bytes, offset: int) -> tuple[int, int]:
    value = 0
    shift = 0
    while shift <= 28:
        require(offset < len(data), "truncated compact varint")
        byte = data[offset]
        offset += 1
        value |= (byte & 0x7F) << shift
        if byte < 0x80:
            return value, offset
        shift += 7
    raise AcceptanceError("overlong compact varint")


def decode_compact(data: bytes, offset: int) -> tuple[dict, int]:
    require(offset < len(data), "truncated compact record")
    control = data[offset]
    offset += 1
    record = {
        "status": control & 0x01,
        "complete_fields": (control >> 1) & 0x07,
        "missing_mask": (control >> 4) & 0x0F,
        "fields": [],
    }
    for _ in range(4):
        require(offset < len(data), "truncated compact field metadata")
        meta = data[offset]
        offset += 1
        verdict = meta & 0x03
        boundary = (meta >> 2) & 0x07
        category = (meta >> 5) & 0x07
        length, offset = read_varint(data, offset)
        field_offset = 0
        if verdict == 0:
            field_offset, offset = read_varint(data, offset)
        record["fields"].append(
            {
                "verdict": verdict,
                "boundary": boundary,
                "category": category,
                "length": length,
                "offset": field_offset,
            }
        )
    return record, offset


class ExpectedRecords:
    def __init__(self, expected_dir: Path):
        self.data = (expected_dir / "records.bin").read_bytes()
        require(len(self.data) >= 32, "expected records.bin is too short")
        require(self.data[:7] == b"SPFMT01", "expected records.bin has bad magic")
        self.count = int.from_bytes(self.data[16:24], "little")
        self.offsets = array.array("Q")
        offset = 32
        while offset < len(self.data):
            self.offsets.append(offset)
            _, offset = decode_compact(self.data, offset)
        require(len(self.offsets) == self.count, "expected compact record count mismatch")

    def record(self, global_no: int) -> dict:
        require(1 <= global_no <= self.count, f"global record {global_no} outside expected stream")
        record, _ = decode_compact(self.data, self.offsets[global_no - 1])
        record["global_no"] = global_no
        return record


def read_tsv(path: Path) -> list[dict[str, str]]:
    with path.open("r", encoding="utf-8", newline="") as handle:
        return list(csv.DictReader(handle, delimiter="\t"))


def load_summary(directory: Path) -> dict:
    return json.loads((directory / "summary.json").read_text(encoding="utf-8"))


def generate(exe: Path, out: Path, tier: str, seed: int, root: Path,
             extra: list[str] | None = None) -> dict[str, str]:
    command = [str(exe), "--out", str(out), "--tier", tier, "--seed", str(seed)]
    if extra:
        command.extend(extra)
    result = run(command, root)
    return {"command": " ".join(command), "output": result.stdout.strip()}


def validate(exe: Path, source: Path, out: Path, root: Path,
             chunk: str | None = None, write_rejects: bool = False) -> tuple[dict, float]:
    command = [str(exe), "validate", "--out", str(out), "--input", str(source)]
    if chunk is not None:
        command.extend(["--chunk-size", chunk])
    if write_rejects:
        command.append("--write-rejects")
    started = time.perf_counter()
    result = run(command, root)
    elapsed = time.perf_counter() - started
    summary = load_summary(out)
    require(summary.get("status") == "ok", f"validation did not report ok: {result.stdout}")
    return summary, elapsed


def verify(exe: Path, results: Path, expected: Path, root: Path,
           ignore_batch: bool = False) -> str:
    command = [str(exe), "verify", "--results", str(results), "--expected", str(expected)]
    if ignore_batch:
        command.append("--ignore-batch")
    return run(command, root).stdout.strip()


def query(exe: Path, results: Path, batch: str, record_no: int, root: Path) -> dict:
    result = run(
        [
            str(exe),
            "query",
            "--results",
            str(results),
            "--batch",
            batch,
            "--record",
            str(record_no),
        ],
        root,
    )
    return json.loads(result.stdout)


def compare_summary(actual: dict, expected: dict, context: str) -> None:
    keys = [
        "input_bytes",
        "records",
        "complete_records",
        "unfinished_records",
        "complete_fields",
        "valid_fields",
        "invalid_fields",
        "empty_fields",
        "single_byte_fields",
        "bom_prefixed_fields",
        "partial_fields",
        "missing_fields",
    ]
    for key in keys:
        require(actual[key] == expected[key], f"{context}: {key} {actual[key]} != {expected[key]}")


def compare_queries(exe: Path, results: Path, expected: ExpectedRecords,
                    batches: list[dict[str, str]], root: Path) -> int:
    samples: set[int] = {1, expected.count}
    for boundary in (1, 4096, 4097, 8192, 12289):
        if boundary <= expected.count:
            samples.add(boundary)
    for batch in batches:
        first = int(batch["first_global_record_no"])
        count = int(batch["records"])
        if count:
            samples.add(first)
            samples.add(first + count - 1)

    checked = 0
    for global_no in sorted(samples):
        batch = next(
            b for b in batches
            if int(b["first_global_record_no"]) <= global_no
            < int(b["first_global_record_no"]) + int(b["records"])
        )
        local_no = global_no - int(batch["first_global_record_no"]) + 1
        actual = query(exe, results, batch["batch_name"], local_no, root)
        truth = expected.record(global_no)
        require(actual["global_record_no"] == global_no, f"query mapped global {global_no} incorrectly")
        require(actual["record_status"] == STATUS_NAMES[truth["status"]], "query record status mismatch")
        require(len(actual["fields"]) == 4, "query field count mismatch")
        for index, (field, field_truth) in enumerate(zip(actual["fields"], truth["fields"])):
            require(field["field_id"] == index + 1, "query field id mismatch")
            require(field["verdict"] == VERDICT_NAMES[field_truth["verdict"]], "query verdict mismatch")
            require(field["boundary"] == BOUNDARY_NAMES[field_truth["boundary"]], "query boundary mismatch")
            require(field["length"] == field_truth["length"], "query length mismatch")
            if field_truth["verdict"] == 0:
                require(field["category"] == CATEGORY_NAMES[field_truth["category"]], "query category mismatch")
                require(field["first_invalid_offset"] == field_truth["offset"], "query offset mismatch")
            else:
                require(field["category"] is None, "valid field exposed a category")
                require(field["first_invalid_offset"] is None, "valid field exposed an offset")
        if truth["status"] == 1:
            require(actual["business_state"] == "unfinished_draft", "tail record is not a draft")
            require(actual["indexable"] is False, "tail record was exposed as indexable")
        checked += 1
    return checked


def check_category_tables(actual_results: Path, expected_dir: Path,
                          expected_records: ExpectedRecords) -> tuple[int, int]:
    actual_batches = read_tsv(actual_results / "batches.tsv")
    actual_rows = read_tsv(actual_results / "category_counts.tsv")
    expected_rows = read_tsv(expected_dir / "category_counts.tsv")
    expected_by_key = {(row["batch_name"], row["category"]): int(row["count"]) for row in expected_rows}
    first_global = {row["batch_name"]: int(row["first_global_record_no"]) for row in actual_batches}

    sum_mismatches = 0
    sample_errors = 0
    for batch in actual_batches:
        total = sum(
            int(row["count"]) for row in actual_rows if row["batch_name"] == batch["batch_name"]
        )
        if total != int(batch["invalid_fields"]):
            sum_mismatches += 1

    for row in actual_rows:
        key = (row["batch_name"], row["category"])
        count = int(row["count"])
        if expected_by_key.get(key) != count:
            sample_errors += 1
            continue
        for sample_index in range(1, 4):
            if sample_index > min(3, count):
                continue
            record_no = int(row[f"sample{sample_index}_record_no"])
            field_id = int(row[f"sample{sample_index}_field_id"])
            field_offset = int(row[f"sample{sample_index}_field_offset"])
            if record_no == 0:
                sample_errors += 1
                continue
            global_no = first_global[row["batch_name"]] + record_no - 1
            truth = expected_records.record(global_no)["fields"][field_id - 1]
            if (
                truth["verdict"] != 0
                or CATEGORY_NAMES[truth["category"]] != row["category"]
                or truth["offset"] != field_offset
            ):
                sample_errors += 1
    require(sum_mismatches == 0, f"{sum_mismatches} category count sums disagree with invalid_fields")
    require(sample_errors == 0, f"{sample_errors} category counts or representative positions are wrong")
    return len(actual_rows), len(actual_batches)


def find_case(cases: list[dict[str, str]], predicate) -> dict[str, str]:
    for row in cases:
        if predicate(row):
            return row
    raise AcceptanceError("required boundary case is absent from expected/cases.tsv")


def batch_for_global(batches: list[dict[str, str]], global_no: int) -> dict[str, str]:
    for batch in batches:
        first = int(batch["first_global_record_no"])
        if first <= global_no < first + int(batch["records"]):
            return batch
    raise AcceptanceError(f"global record {global_no} is not covered by batches.tsv")


def check_query_boundary_states(exe: Path, results: Path, cases: list[dict[str, str]],
                                batches: list[dict[str, str]], root: Path) -> None:
    empty_case = find_case(
        cases,
        lambda row: row["boundary"] == "empty"
        and row["record_status"] == "complete"
        and row["verdict"] == "valid",
    )
    for boundary in ("single_byte", "bom_prefixed"):
        find_case(
            cases,
            lambda row, b=boundary: row["boundary"] == b and row["verdict"] == "valid",
        )
    tail_case = find_case(
        cases,
        lambda row: row["record_status"] == "unfinished_tail"
        and row["boundary"] == "partial",
    )

    empty_global = int(empty_case["global_record_no"])
    empty_batch = batch_for_global(batches, empty_global)
    empty_local = empty_global - int(empty_batch["first_global_record_no"]) + 1
    empty_query = query(exe, results, empty_batch["batch_name"], empty_local, root)
    empty_field = empty_query["fields"][int(empty_case["field_id"]) - 1]
    require(empty_field["is_empty"] is True, "empty field is not marked empty")
    require(empty_field["verdict"] == "valid", "empty field is not a valid empty value")
    require(empty_query["record_status"] == "complete", "empty record is not complete")

    tail_global = int(tail_case["global_record_no"])
    tail_batch = batch_for_global(batches, tail_global)
    tail_local = tail_global - int(tail_batch["first_global_record_no"]) + 1
    tail_query = query(exe, results, tail_batch["batch_name"], tail_local, root)
    tail_field = tail_query["fields"][int(tail_case["field_id"]) - 1]
    require(tail_field["boundary"] == "partial", "partial tail boundary was lost")
    require(tail_field["verdict"] == "unfinished", "partial tail was classified as valid or invalid")
    require(tail_query["business_state"] == "unfinished_draft", "partial tail is not a draft")
    require(tail_query["indexable"] is False, "partial tail was indexed")


def split_archive(source: Path, destination: Path) -> int:
    files = sorted((source / "batches").glob("*.spf"))
    require(bool(files), "no archive files found")
    stream = b"".join(path.read_bytes() for path in files)
    cuts: set[int] = {0, len(stream)}
    frames = 0
    offset = 0
    while frames < 24 and offset + 5 <= len(stream):
        length = int.from_bytes(stream[offset:offset + 4], "big")
        if length < 5 or offset + length > len(stream):
            break
        cuts.update(
            value
            for value in (offset + 1, offset + 2, offset + 3, offset + 5, offset + 6)
            if offset < value < len(stream)
        )
        offset += length
        frames += 1
    for value in range(4093, len(stream), 4093):
        cuts.add(value)
    ordered = sorted(cuts)
    shutil.rmtree(destination, ignore_errors=True)
    destination.mkdir(parents=True)
    for index, (start, end) in enumerate(zip(ordered, ordered[1:])):
        (destination / f"part-{index:06d}.bin").write_bytes(stream[start:end])
    return len(ordered) - 1


def selected_combo(throughput: float, rss_mib: float, latency: float) -> int | None:
    combos = [
        (rss_mib <= 192.0 and throughput >= 100.0 and latency <= 2.0),
        (rss_mib <= 256.0 and throughput >= 180.0 and latency <= 1.6),
        (throughput >= 320.0 and rss_mib <= 448.0 and latency <= 1.2),
    ]
    for index, passed in enumerate(combos, start=1):
        if passed:
            return index
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", default="build")
    parser.add_argument("--work-dir", default="/tmp/specfmt-acceptance")
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--quick", action="store_true", help="skip the 600-900 MiB tier")
    args = parser.parse_args()

    root = Path(__file__).resolve().parent.parent
    build = root / args.build_dir
    work = Path(args.work_dir).resolve()
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    report: dict = {"status": "running", "checks": {}, "metrics": {}, "generation": []}

    try:
        if not args.skip_build:
            run(["cmake", "-S", str(root), "-B", str(build), "-DCMAKE_BUILD_TYPE=Release"], root)
            run(["cmake", "--build", str(build), "--parallel", str(max(1, os.cpu_count() or 1))], root)
        run(["ctest", "--test-dir", str(build), "--output-on-failure"], root)
        exe = build / "specfmt"
        gen = build / "specfmt_gen"
        require(exe.is_file() and gen.is_file(), "release binaries are missing")

        tiny = work / "tiny"
        tiny_missing = work / "tiny-missing"
        tiny_header = work / "tiny-header"
        medium = work / "medium"
        single16 = work / "single16"
        latency128 = work / "latency128"
        large = work / "large"
        report["generation"].append(generate(gen, tiny, "tiny", 101, root))
        report["generation"].append(
            generate(gen, tiny_missing, "tiny", 102, root, ["--files", "1", "--truncate", "missing_fields"])
        )
        report["generation"].append(
            generate(gen, tiny_header, "tiny", 103, root, ["--files", "1", "--truncate", "partial_header"])
        )
        # The measured workloads are read tests. Generate each measured corpus
        # immediately before its run and flush prior writes so neither corpus
        # generation nor writeback backlog is charged to the validator.
        os.sync()

        chunk_summaries = {}
        baseline_summary = None
        for chunk in ("1", "3", "17", "4096", "4MiB"):
            out = work / "tiny-results" / f"chunk-{chunk}"
            summary, _ = validate(exe, tiny / "batches", out, root, chunk=chunk)
            verify(exe, out, tiny / "expected", root)
            if baseline_summary is None:
                baseline_summary = summary
            else:
                compare_summary(summary, baseline_summary, f"tiny chunk {chunk}")
            chunk_summaries[chunk] = summary
        expected_tiny = load_summary(tiny / "expected")
        compare_summary(baseline_summary, expected_tiny, "tiny expected stream")
        require(baseline_summary["empty_fields"] > 0, "corpus has no empty-field case")
        require(baseline_summary["single_byte_fields"] > 0, "corpus has no single-byte case")
        require(baseline_summary["bom_prefixed_fields"] > 0, "corpus has no BOM case")
        require(baseline_summary["partial_fields"] > 0, "corpus has no partial-tail case")
        report["checks"]["tiny_chunk_invariance"] = {"chunks": list(chunk_summaries), "records": baseline_summary["records"]}

        split_dir = work / "tiny-split"
        part_count = split_archive(tiny, split_dir)
        for chunk in ("1", "3"):
            out = work / "tiny-split-results" / f"chunk-{chunk}"
            summary, _ = validate(exe, split_dir, out, root, chunk=chunk)
            verify(exe, out, tiny / "expected", root, ignore_batch=True)
            compare_summary(summary, expected_tiny, f"split chunk {chunk}")
        report["checks"]["arbitrary_archive_split"] = {"parts": part_count, "chunks": ["1", "3"]}

        for name, variant, missing_count in (
            ("missing_fields_tail", tiny_missing, 2),
            ("partial_header_tail", tiny_header, 4),
        ):
            out = work / "variant-results" / name
            summary, _ = validate(exe, variant / "batches", out, root, chunk="1")
            verify(exe, out, variant / "expected", root)
            compare_summary(summary, load_summary(variant / "expected"), name)
            require(summary["unfinished_records"] == 1, f"{name}: unfinished record count is wrong")
            require(summary["missing_fields"] == missing_count, f"{name}: missing-field count is wrong")
        report["checks"]["tail_variants"] = ["partial_field", "missing_fields", "partial_header"]

        reject_out = work / "tiny-results" / "with-rejects"
        reject_summary, _ = validate(exe, tiny / "batches", reject_out, root, write_rejects=True)
        verify(exe, reject_out, tiny / "expected", root)
        reject_rows = read_tsv(reject_out / "rejects.tsv")
        require(len(reject_rows) == reject_summary["invalid_fields"], "rejects.tsv row count mismatch")
        report["checks"]["reject_export"] = {"rows": len(reject_rows)}

        cases = read_tsv(tiny / "expected" / "cases.tsv")
        expected_tiny_records = ExpectedRecords(tiny / "expected")
        tiny_batches = read_tsv(reject_out / "batches.tsv")
        check_query_boundary_states(exe, reject_out, cases, tiny_batches, root)
        query_count = compare_queries(exe, reject_out, expected_tiny_records, tiny_batches, root)
        category_rows, _ = check_category_tables(reject_out, tiny / "expected", expected_tiny_records)
        report["checks"]["query_consistency"] = {"queries": query_count, "category_rows": category_rows}

        medium_out = work / "medium-results"
        report["generation"].append(generate(gen, medium, "medium", 201, root))
        os.sync()
        medium_summary, _ = validate(exe, medium / "batches", medium_out, root)
        verify(exe, medium_out, medium / "expected", root)
        medium_expected = load_summary(medium / "expected")
        compare_summary(medium_summary, medium_expected, "medium")
        medium_records = ExpectedRecords(medium / "expected")
        medium_batches = read_tsv(medium_out / "batches.tsv")
        medium_queries = compare_queries(exe, medium_out, medium_records, medium_batches, root)
        check_category_tables(medium_out, medium / "expected", medium_records)

        single16_out = work / "single16-results"
        report["generation"].append(
            generate(gen, single16, "medium", 202, root, ["--files", "1", "--mib-per-file", "16"])
        )
        os.sync()
        single16_summary, latency16 = validate(exe, single16 / "batches", single16_out, root)
        verify(exe, single16_out, single16 / "expected", root)
        compare_summary(single16_summary, load_summary(single16 / "expected"), "single 16 MiB")

        latency_out = work / "latency128-results"
        report["generation"].append(generate(gen, latency128, "latency", 203, root))
        os.sync()
        latency_summary, latency128_seconds = validate(exe, latency128 / "batches", latency_out, root)
        verify(exe, latency_out, latency128 / "expected", root)
        compare_summary(latency_summary, load_summary(latency128 / "expected"), "single 128 MiB")
        latency = max(latency16, latency128_seconds)

        require(medium_summary["input_mib"] >= 240.0 and medium_summary["input_mib"] <= 600.0, "medium tier outside 240-600 MiB")
        require(medium_summary["throughput_mib_per_s"] >= 180.0, "medium throughput below 180 MiB/s")
        require(medium_summary["peak_rss_mib"] <= 384.0, "medium peak RSS above 384 MiB")
        medium_combo = selected_combo(medium_summary["throughput_mib_per_s"], medium_summary["peak_rss_mib"], latency)
        require(medium_combo is not None, "medium tier matches no allowed resource/latency combination")
        report["metrics"]["medium"] = {
            "mib": medium_summary["input_mib"],
            "throughput_mib_s": medium_summary["throughput_mib_per_s"],
            "peak_rss_mib": medium_summary["peak_rss_mib"],
            "queries": medium_queries,
            "combo": medium_combo,
        }

        if not args.quick:
            large_out = work / "large-results"
            report["generation"].append(generate(gen, large, "large", 301, root))
            os.sync()
            large_summary, _ = validate(exe, large / "batches", large_out, root)
            verify(exe, large_out, large / "expected", root)
            compare_summary(large_summary, load_summary(large / "expected"), "large")
            require(large_summary["input_mib"] >= 600.0 and large_summary["input_mib"] <= 900.0, "large tier outside 600-900 MiB")
            require(large_summary["throughput_mib_per_s"] >= 120.0, "large throughput below 120 MiB/s")
            require(large_summary["peak_rss_mib"] <= 448.0, "large peak RSS above 448 MiB")
            large_combo = selected_combo(large_summary["throughput_mib_per_s"], large_summary["peak_rss_mib"], latency)
            require(large_combo is not None, "large tier matches no allowed resource/latency combination")
            report["metrics"]["large"] = {
                "mib": large_summary["input_mib"],
                "throughput_mib_s": large_summary["throughput_mib_per_s"],
                "peak_rss_mib": large_summary["peak_rss_mib"],
                "combo": large_combo,
            }

        report["metrics"]["latency"] = {
            "single_16_mib_seconds": latency16,
            "single_128_mib_seconds": latency128_seconds,
            "worst_seconds": latency,
            "single_128_peak_rss_mib": latency_summary["peak_rss_mib"],
        }
        report["status"] = "ok"
        report_path = work / "acceptance-report.json"
        report_path.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(json.dumps(report, indent=2, sort_keys=True))
        print(f"ACCEPTANCE_OK report={report_path}")
        return 0
    except AcceptanceError as error:
        report["status"] = "failed"
        report["error"] = str(error)
        report_path = work / "acceptance-report.json"
        report_path.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"ACCEPTANCE_FAILED: {error}", file=sys.stderr)
        print(f"report={report_path}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
