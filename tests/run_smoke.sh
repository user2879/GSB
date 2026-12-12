#!/usr/bin/env bash
set -euo pipefail

BIN=${1:-./reef_diag}
OUT_ROOT=${2:-build/smoke}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

rm -rf "$OUT_ROOT"
python3 tools/generate_synthetic.py --records 50000 --out-dir "$OUT_ROOT/data" >/dev/null
"$BIN" --ledger "$OUT_ROOT/data/ledger.csv" \
       --coverage-reference "$OUT_ROOT/data/coverage_reference.csv" \
       --decision-reference "$OUT_ROOT/data/reusable_decisions.csv" \
       --output-dir "$OUT_ROOT/out" --quiet
python3 tools/verify.py "$OUT_ROOT/data" "$OUT_ROOT/out"

"$BIN" --ledger "$OUT_ROOT/data/ledger.csv" --output-dir "$OUT_ROOT/out_no_refs" --quiet >/dev/null
python3 - "$OUT_ROOT/out_no_refs/summary.json" <<'PY'
import json, sys
j = json.load(open(sys.argv[1], encoding="utf-8"))
assert j["coverage"]["out_of_bounds_transects"] == 0
assert j["coverage"]["vanished_zero_area"] == 0
assert j["decisions"]["reusable_on_missing_or_single"] == 0
assert j["decisions"]["reusable_on_directional"] == 0
assert j["range_invariance"]["decision_differences"] == 0
PY

python3 - "$OUT_ROOT/data/ledger.csv" "$OUT_ROOT/ledger_zh.tsv" <<'PY'
import csv, sys
with open(sys.argv[1], newline="", encoding="utf-8") as src, open(sys.argv[2], "w", newline="", encoding="utf-8") as dst:
    reader = csv.reader(src)
    next(reader)
    writer = csv.writer(dst, delimiter="\t")
    writer.writerow(["样带标识", "海域标识", "航次编号", "活珊瑚", "藻类", "裸底", "砂", "其他", "勘测面积", "调查努力量", "复测标记"])
    for index, row in enumerate(reader):
        if index >= 3000:
            break
        writer.writerow(row)
PY
"$BIN" --ledger "$OUT_ROOT/ledger_zh.tsv" --output-dir "$OUT_ROOT/out_zh" --quiet >/dev/null
python3 - "$OUT_ROOT/out_zh/summary.json" <<'PY'
import json, sys
j = json.load(open(sys.argv[1], encoding="utf-8"))
assert j["records"]["total"] == 3000
assert j["records"]["malformed_excluded"] == 0
PY

python3 - "$OUT_ROOT/data/coverage_reference.csv" "$OUT_ROOT/data/reusable_decisions.csv" "$OUT_ROOT" <<'PY'
import csv, sys
coverage_src, decision_src, root = sys.argv[1:]

with open(coverage_src, newline="", encoding="utf-8") as src, \
     open(f"{root}/coverage_nohdr.csv", "w", newline="", encoding="utf-8") as dst:
    rows = csv.reader(src)
    next(rows)
    csv.writer(dst).writerows(rows)

with open(decision_src, newline="", encoding="utf-8") as src, \
     open(f"{root}/decisions_nohdr.csv", "w", newline="", encoding="utf-8") as dst, \
     open(f"{root}/decisions_reusable_onecol.csv", "w", newline="", encoding="utf-8") as dst_one:
    rows = csv.DictReader(src)
    writer = csv.writer(dst)
    writer_one = csv.writer(dst_one)
    writer_one.writerow(["transect_id"])
    for row in rows:
        out = [row["transect_id"], row["region_id"], row["decision"], row["reason"]]
        writer.writerow(out)
        if row["decision"] == "可沿用":
            writer_one.writerow([row["transect_id"]])
PY

"$BIN" --ledger "$OUT_ROOT/data/ledger.csv" \
       --coverage-reference "$OUT_ROOT/coverage_nohdr.csv" \
       --decision-reference "$OUT_ROOT/decisions_nohdr.csv" \
       --output-dir "$OUT_ROOT/out_nohdr_refs" --quiet >/dev/null
python3 - "$OUT_ROOT/out_nohdr_refs/summary.json" <<'PY'
import json, sys
j = json.load(open(sys.argv[1], encoding="utf-8"))
assert j["status"] == "ok"
assert j["coverage_reference_audit"]["comparisons"] > 0
assert j["coverage_reference_audit"]["max_relative_deviation"] <= 0.02
assert j["decision_reference_audit"]["exact_labeled"] > 0
assert j["decision_reference_audit"]["exact_agreement"] >= 0.94
PY

"$BIN" --ledger "$OUT_ROOT/data/ledger.csv" \
       --coverage-reference "$OUT_ROOT/data/coverage_reference.csv" \
       --decision-reference "$OUT_ROOT/decisions_reusable_onecol.csv" \
       --output-dir "$OUT_ROOT/out_onecol_ref" --quiet >/dev/null
python3 - "$OUT_ROOT/out_onecol_ref/summary.json" <<'PY'
import json, sys
j = json.load(open(sys.argv[1], encoding="utf-8"))
assert j["status"] == "ok"
assert j["decision_reference_audit"]["binary_agreement"] >= 0.94
assert j["decision_reference_audit"]["exact_agreement"] >= 0.94
PY

echo "smoke tests passed"
