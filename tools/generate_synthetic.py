#!/usr/bin/env python3
import argparse
import csv
import math
import random
from collections import defaultdict
from pathlib import Path

CATS = ["live_coral", "algae", "bare_substrate", "sand", "other"]


def allocate_counts(total, shares, rng):
    raw = [max(0.0, shares[i] * rng.uniform(0.88, 1.12)) for i in range(5)]
    s = sum(raw)
    if s <= 0:
        return [0, 0, 0, 0, 0]
    scaled = [total * value / s for value in raw]
    counts = [int(math.floor(value)) for value in scaled]
    remainder = total - sum(counts)
    order = sorted(range(5), key=lambda i: scaled[i] - counts[i], reverse=True)
    for i in order[:remainder]:
        counts[i] += 1
    return counts


def add_counts(dst, src):
    for i in range(5):
        dst[i] += src[i]


def effective_area(counts, area, effort):
    total = sum(counts)
    tolerance = max(1e-9, 1e-6 * max(1.0, abs(area)))
    if abs(total - area) <= tolerance and area > 0:
        return float(area)
    if total > 0 and abs(total - area) > tolerance:
        return float(total)
    if total == 0 and area > 0:
        return float(area)
    if area == 0:
        return float(effort) if effort > 0 else 1.0
    return float(area) if area > 0 else 1.0


def write_csv(path, header, rows):
    with path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(header)
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description="Generate a deterministic coral-cover ledger and review lists")
    parser.add_argument("--records", type=int, default=240000)
    parser.add_argument("--out-dir", default="build/synthetic_240k")
    parser.add_argument("--seed", type=int, default=20261212)
    args = parser.parse_args()

    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)

    regions = [f"R{i:02d}" for i in range(1, 6)]
    voyages = [f"V{i:02d}" for i in range(1, 5)]
    transects = []
    transect_region = {}
    pattern = {}
    for i in range(24):
        tid = f"T{i + 1:02d}"
        transects.append(tid)
        transect_region[tid] = regions[i % len(regions)]
        if i < 12:
            pattern[tid] = "stable"
        elif i < 15:
            pattern[tid] = "decline"
        elif i < 17:
            pattern[tid] = "composition_shift"
        elif i < 19:
            pattern[tid] = "missing"
        elif i < 21:
            pattern[tid] = "single"
        elif i < 22:
            pattern[tid] = "all_zero"
        elif i < 23:
            pattern[tid] = "mild_drift"
        else:
            pattern[tid] = "one_category_zero"

    active_cells = 0
    cell_plan = {}
    for tid in transects:
        p = pattern[tid]
        if p == "single":
            used = voyages[:1]
        elif p == "missing":
            used = voyages[:3]
        else:
            used = voyages
        for voyage in used:
            cell_plan[(tid, voyage)] = True
            active_cells += 1

    base_per_cell = max(8, int(args.records / (active_cells * 1.06)))
    rows = []
    seen = set()
    aggregate_tv = defaultdict(lambda: {"counts": [0.0] * 5, "area": 0.0, "records": 0, "dup": 0})
    aggregate_t = defaultdict(lambda: {"counts": [0.0] * 5, "area": 0.0, "records": 0, "dup": 0})

    for tid in transects:
        transect_rng = random.Random(f"{args.seed}:{tid}")
        base = [transect_rng.uniform(0.12, 0.30), transect_rng.uniform(0.10, 0.24), transect_rng.uniform(0.16, 0.28), transect_rng.uniform(0.12, 0.24), 0.0]
        if pattern[tid] == "one_category_zero":
            base[1] = 0.0
        base[4] = max(0.03, 1.0 - sum(base[:4]))
        s = sum(base)
        base = [value / s for value in base]

        for voyage in voyages:
            if (tid, voyage) not in cell_plan:
                continue
            cell_rng = random.Random(f"{args.seed}:{tid}:{voyage}")
            idx = voyages.index(voyage)
            if pattern[tid] == "decline":
                live_shift = -0.045 * idx
            elif pattern[tid] == "composition_shift":
                live_shift = 0.0
            elif pattern[tid] == "mild_drift":
                live_shift = -0.012 * idx
            else:
                live_shift = 0.0
            shares = list(base)
            shares[0] = max(0.005, shares[0] + live_shift + cell_rng.uniform(-0.006, 0.006))
            if pattern[tid] == "composition_shift":
                shares[1] = max(0.005, shares[1] + 0.040 * idx + cell_rng.uniform(-0.004, 0.004))
                shares[2] = max(0.005, shares[2] - 0.025 * idx)
            else:
                shares[1] = max(0.0, shares[1] + cell_rng.uniform(-0.004, 0.004))
                shares[2] = max(0.0, shares[2] - live_shift * 0.45 + cell_rng.uniform(-0.004, 0.004))
            if pattern[tid] == "one_category_zero":
                shares[1] = 0.0
            shares[4] = max(0.0, shares[4] + cell_rng.uniform(-0.003, 0.003))
            s = sum(shares)
            shares = [value / s for value in shares]

            for j in range(base_per_cell):
                area = cell_rng.randint(80, 120)
                if pattern[tid] == "all_zero":
                    counts = [0, 0, 0, 0, 0]
                else:
                    counts = allocate_counts(area, shares, cell_rng)
                effort = round(cell_rng.uniform(8.0, 16.0), 3)
                flag = 1 if (j % 7 == 0) else 0
                record = [tid, transect_region[tid], voyage, *counts, area, effort, flag]

                marker = cell_rng.random()
                if pattern[tid] == "all_zero":
                    marker = 1.0
                if marker < 0.0025:
                    counts = list(counts)
                    counts[0] += max(1, area // 40)
                    record = [tid, transect_region[tid], voyage, *counts, area, effort, flag]
                elif marker < 0.0050:
                    record = [tid, transect_region[tid], voyage, 0, 0, 0, 0, 0, 0, effort, flag]
                elif marker < 0.0065:
                    record = [tid, transect_region[tid], voyage, *counts, area, effort, ""]

                key = tuple(record)
                duplicate = j % 19 == 0
                if key in seen:
                    duplicate = True
                if key not in seen:
                    seen.add(key)
                    area_eff = effective_area(record[3:8], float(record[8]), float(record[9]))
                    for target in (aggregate_tv[(tid, voyage)], aggregate_t[tid]):
                        for i in range(5):
                            target["counts"][i] += record[3 + i]
                        target["area"] += area_eff
                        target["records"] += 1
                else:
                    aggregate_tv[(tid, voyage)]["dup"] += 1
                    aggregate_t[tid]["dup"] += 1
                rows.append(record)
                if duplicate:
                    rows.append(list(record))

    if len(rows) < args.records:
        filler = list(rows[-1])
        rows.extend(list(filler) for _ in range(args.records - len(rows)))

    ledger = out / "ledger.csv"
    write_csv(ledger, ["transect_id", "region_id", "voyage_id", *CATS, "area", "effort", "resurvey"], rows)

    cov_rows = []
    for (tid, voyage), agg in sorted(aggregate_tv.items()):
        if agg["area"] <= 0:
            continue
        cov_rows.append([tid, transect_region[tid], voyage, *[agg["counts"][i] / agg["area"] for i in range(5)]])
    coverage_reference = out / "coverage_reference.csv"
    write_csv(coverage_reference, ["transect_id", "region_id", "voyage_id", *[c + "_ratio" for c in CATS]], cov_rows)

    decision_rows = []
    for tid in transects:
        p = pattern[tid]
        if p in {"missing", "single"}:
            decision = "须追加样带"
            reason = "整样带整航次缺测或仅一个航次"
        elif p == "decline" or p == "composition_shift":
            decision = "结论不可用"
            reason = "完整轮次中类别构成方向性变化"
        elif p in {"all_zero", "mild_drift"}:
            decision = "须追加样带"
            reason = "低覆盖或轻微漂移需追加复核"
        else:
            decision = "可沿用"
            reason = "完整轮次且类别构成稳定"
        decision_rows.append([tid, transect_region[tid], decision, reason])
    decisions = out / "reusable_decisions.csv"
    write_csv(decisions, ["transect_id", "region_id", "decision", "reason"], decision_rows)

    manifest = out / "manifest.txt"
    manifest.write_text(
        f"seed={args.seed}\nrecords={len(rows)}\nactive_cells={active_cells}\nbase_per_cell={base_per_cell}\n"
        + "".join(f"{tid},{transect_region[tid]},{pattern[tid]}\n" for tid in transects),
        encoding="utf-8",
    )
    print(f"wrote {len(rows)} ledger rows to {ledger}")
    print(f"coverage reference: {coverage_reference}")
    print(f"decision reference: {decisions}")


if __name__ == "__main__":
    main()
