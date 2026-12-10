#!/usr/bin/env bash
# Build the project and run the full acceptance harness.
# Usage: tools/run_acceptance.sh [extra args forwarded to acceptance.py]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build"

cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" -j "$(nproc)"

exec python3 "$ROOT/tools/acceptance.py" --repo "$ROOT" --build-dir build "$@"
