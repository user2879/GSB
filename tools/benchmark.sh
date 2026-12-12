#!/usr/bin/env bash
set -euo pipefail

BIN=${1:-./reef_diag}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

for N in 50000 240000; do
  DIR="build/bench_${N}"
  rm -rf "$DIR"
  python3 tools/generate_synthetic.py --records "$N" --out-dir "$DIR/data" >/dev/null
  /usr/bin/time -f "scale=${N} elapsed=%e rss_kb=%M" \
    "$BIN" --ledger "$DIR/data/ledger.csv" \
           --coverage-reference "$DIR/data/coverage_reference.csv" \
           --decision-reference "$DIR/data/reusable_decisions.csv" \
           --output-dir "$DIR/out" --quiet
  python3 tools/verify.py "$DIR/data" "$DIR/out"
done

python3 - <<'PY'
import csv, json
from pathlib import Path

def live_map(path):
    with open(path, newline="", encoding="utf-8") as handle:
        return {row["transect_id"]: float(row["live_coral_ratio"]) for row in csv.DictReader(handle)}

a = live_map(Path("build/bench_50000/out/transect_coverage.csv"))
b = live_map(Path("build/bench_240000/out/transect_coverage.csv"))
diffs = [abs(a[k] - b[k]) for k in a.keys() & b.keys()]
print(f"50k-vs-240k max live-coral absolute difference={max(diffs):.8f}")
assert max(diffs) <= 0.02, diffs
for scale in (50000, 240000):
    summary = json.load(open(f"build/bench_{scale}/out/summary.json", encoding="utf-8"))
    assert summary["status"] == "ok", summary
print("benchmark passed")
PY
