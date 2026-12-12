#!/usr/bin/env bash
# One-command verification for the AstroNotify/1 rectification kernel.
#   1. configure + build (Release)
#   2. run GoogleTest suite
#   3. generate deterministic corpora and run the zero-diff acceptance matrix
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

CMAKE="${CMAKE:-cmake}"
BUILD_DIR="${BUILD_DIR:-build}"
JOBS="${JOBS:-$(nproc)}"

echo "==> Configure (Release)"
"$CMAKE" -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release

echo "==> Build"
"$CMAKE" --build "$BUILD_DIR" -j"$JOBS"

echo "==> Unit / integration tests"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo "==> Acceptance matrix (generator + multi-chunk zero-diff)"
python3 tools/acceptance.py

echo "==> Done. Report: work/acceptance/report.json"
