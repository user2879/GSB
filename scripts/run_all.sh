#!/usr/bin/env bash
# End-to-end generation, truth build, search and verification for the three
# required loads. All measured wall time is the search program's own
# steady_clock end-to-end timer; peak RSS comes from getrusage(RUSAGE_SELF).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
BIN=./build
THREADS="${THREADS:-$(nproc)}"

mkdir -p data runs

run_scale() {
  local name="$1" n="$2" batches="$3" q="$4" target_n="$5" target_q="$6"
  local d="data/$name" a="runs/${name}_identity" b="runs/${name}_shuffled"
  mkdir -p "$d" "$a" "$b"
  echo "=== [$name] generate n=$n batches=$batches q=$q ==="
  $BIN/generate_data --out "$d" --n "$n" --batches "$batches" --queries "$q"
  echo "=== [$name] independent 256-D ground truth ==="
  $BIN/build_truth --data "$d"
  echo "=== [$name] search (identity ingestion) ==="
  $BIN/knn_search --data "$d" --out "$a" --threads "$THREADS" --ingestion identity
  echo "=== [$name] search (shuffled ingestion, same archive) ==="
  $BIN/knn_search --data "$d" --out "$b" --threads "$THREADS" --ingestion shuffled
  echo "=== [$name] scale verification ==="
  $BIN/verify --mode scale --data "$d" --run-a "$a" --target-n "$target_n" --target-q "$target_q"
  echo "=== [$name] ingestion-order independence ==="
  $BIN/verify --mode ingestion --run-a "$a" --run-b "$b"
}

run_scale small 40000 12 400 40000 400
run_scale mid 80000 24 600 80000 600
run_scale full 120000 32 1000 120000 1000

echo "=== cross-scale anomaly flag stability (40k vs 120k) ==="
$BIN/verify --mode cross-scale --run-a runs/small_identity --run-b runs/full_identity

echo "ALL SCENARIOS COMPLETED"
