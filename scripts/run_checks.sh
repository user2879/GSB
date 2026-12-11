#!/usr/bin/env bash
# One-click build + unit tests + independent acceptance matrix.
#
# Usage:
#   scripts/run_checks.sh                 # build, ctest, matrix 20k/300k x seeds 11,2024
#   ACCEPT_SEEDS=11 ACCEPT_LENGTHS=20000 scripts/run_checks.sh   # quick smoke
#   SKIP_ACCEPTANCE=1 scripts/run_checks.sh                   # build + tests only
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
BUILD_TYPE="${CMAKE_BUILD_TYPE:-Release}"
ACCEPT_SEEDS="${ACCEPT_SEEDS:-11,2024}"
ACCEPT_LENGTHS="${ACCEPT_LENGTHS:-20000,300000}"
EDGE_COUNT="${EDGE_COUNT:-96}"

cd "$ROOT"

echo "==> [1/4] CMake configure ($BUILD_TYPE) -> $BUILD_DIR"
cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$BUILD_TYPE"

echo "==> [2/4] Build"
cmake --build "$BUILD_DIR" -j"$(nproc 2>/dev/null || echo 2)"

echo "==> [3/4] Unit tests + CTest"
"$BUILD_DIR/acoustic_tests"
ctest --test-dir "$BUILD_DIR" --output-on-failure

if [[ "${SKIP_ACCEPTANCE:-0}" == "1" ]]; then
  echo "SKIP_ACCEPTANCE=1; done after unit tests."
  exit 0
fi

echo "==> [4/4] Independent acceptance matrix (seeds=$ACCEPT_SEEDS lengths=$ACCEPT_LENGTHS)"
python3 "$ROOT/tools/acceptance.py" all \
  --repo-root "$ROOT" \
  --binary "$BUILD_DIR/acoustic_archive" \
  --work "$ROOT/work/acceptance" \
  --seeds "$ACCEPT_SEEDS" \
  --lengths "$ACCEPT_LENGTHS" \
  --edge-count "$EDGE_COUNT"

echo "==> All checks passed. Report: $ROOT/work/acceptance/acceptance-report.json"
