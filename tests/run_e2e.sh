#!/usr/bin/env bash
# End-to-end reconciliation + performance gate.
# Usage: ./tests/run_e2e.sh [build_dir]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/${1:-build}"
DISP="$BIN/bike_dispatch"
REF="$BIN/refgen"
DATA="$ROOT/data"
mkdir -p "$DATA"

fail() { echo "FAIL: $*" >&2; exit 1; }

run_case() {
    local name="$1" nrec="$2" nq="$3" nst="$4" mode="$5" seed="$6" span="$7" cap="$8"
    local r="$DATA/${name}_r.txt" q="$DATA/${name}_q.txt" exp="$DATA/${name}_exp.txt"
    "$REF" gen "$r" "$q" "$nrec" "$nq" "$nst" "$mode" "$seed" "$span" "$cap"
    "$REF" expected "$r" "$q" "$exp" "$cap"
    local out
    out="$("$DISP" verify "$r" "$q" "$exp" --threads 16)"
    echo "[$name] $out"
    grep -q "mismatch_lines=0 " <<<"$out" || fail "$name reconciliation"
    grep -q "mismatch_queries=0" <<<"$out" || fail "$name query reconciliation"
}

echo "== correctness reconciliation (independent reference) =="
run_case edge1 100000 400 80 edge 1 150000 40
run_case edge2 120000 500 120 edge 7 250000 25
run_case scale1 300000 700 200 scale 13 1000000 40

echo "== determinism across thread counts =="
r="$DATA/edge1_r.txt"; q="$DATA/edge1_q.txt"
for t in 1 2 8 16; do
    "$DISP" run "$r" "$q" "$DATA/det_$t.txt" --threads "$t" >/dev/null 2>&1
done
a="$(md5sum "$DATA/det_1.txt" | cut -d' ' -f1)"
for t in 2 8 16; do
    [ "$(md5sum "$DATA/det_$t.txt" | cut -d' ' -f1)" = "$a" ] || fail "thread determinism t=$t"
done
echo "thread determinism OK ($a)"

echo "== performance gates (wall time + peak RSS via /usr/bin/time) =="
measure() {
    local label="$1" nrec="$2" nq="$3" nst="$4" limit_s="$5" limit_kb="$6"
    "$REF" gen "$DATA/perf_r.txt" "$DATA/perf_q.txt" "$nrec" "$nq" "$nst" scale 23 4000000 40
    local log="$DATA/perf_${label}.log"
    /usr/bin/time -v "$DISP" run "$DATA/perf_r.txt" "$DATA/perf_q.txt" \
        "$DATA/perf_out.txt" --threads 16 >"$log" 2>&1
    local rss kb
    rss="$(grep 'Maximum resident' "$log" | grep -oE '[0-9]+')"
    kb="$rss"
    local elapsed
    elapsed="$(grep elapsed_ms "$log" | grep -oE 'elapsed_ms=[0-9.]+' | cut -d= -f2)"
    printf '%s: elapsed=%sms peak_rss=%sMiB (limits %ss / %sMiB)\n' \
        "$label" "$elapsed" "$((kb / 1024))" "$limit_s" "$((limit_kb / 1024))"
    awk "BEGIN{exit !($elapsed <= $limit_s * 1000)}" || fail "$label time"
    [ "$kb" -le "$limit_kb" ] || fail "$label memory"
}

# Small tier: <=500k records, <=500 queries -> 2.5s, 640 MiB.
measure small 500000 500 300 2.5 $((640 * 1024))
# Large tier: up to 2M records, 2000 queries -> 6s, 512 MiB.
measure large 2000000 2000 800 6 $((512 * 1024))

echo "ALL E2E CHECKS PASSED"
