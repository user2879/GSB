#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT}/build"

cmake -S "${ROOT}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release
cmake --build "${BUILD_DIR}" -j"$(nproc)"
ctest --test-dir "${BUILD_DIR}" --output-on-failure

python3 "${ROOT}/tools/generate_corpus.py" --out "${ROOT}/work/corpus"
python3 "${ROOT}/tools/acceptance.py" "$@"

echo
echo "Acceptance report: ${ROOT}/work/acceptance/report.json"
