#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT}/build"
WORK_DIR="${ROOT}/work/verify"
FIXTURE_DIR="${WORK_DIR}/fixture"
FIXTURE_OUT="${WORK_DIR}/fixture-out"
STRESS_DIR="${WORK_DIR}/stress"
STRESS_OUT="${WORK_DIR}/stress-out"

echo "[1/7] Configure and build Release kernel + GoogleTest binary"
cmake -S "${ROOT}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release
cmake --build "${BUILD_DIR}" --parallel "$(nproc)"

echo "[2/7] Run unit tests"
ctest --test-dir "${BUILD_DIR}" --output-on-failure

echo "[3/7] Generate deterministic mixed-category fixture"
python3 "${ROOT}/tools/generate_dataset.py" \
  --out "${FIXTURE_DIR}" --batches 180 --seed 31

echo "[4/7] Run independent acceptance checks on mixed fixture"
python3 "${ROOT}/tools/acceptance.py" \
  --observations "${FIXTURE_DIR}/observations.csv" \
  --reference "${FIXTURE_DIR}/reference.csv" \
  --output-dir "${FIXTURE_OUT}" \
  --kernel "${BUILD_DIR}/seedlab-kernel" \
  --run-kernel \
  --expected-resample "${FIXTURE_DIR}/expected_resample.txt" \
  --report "${WORK_DIR}/fixture-acceptance.json"

echo "[5/7] Check row-order invariance on mixed fixture"
python3 "${ROOT}/tools/check_order.py" \
  --observations "${FIXTURE_DIR}/observations.csv" \
  --reference "${FIXTURE_DIR}/reference.csv" \
  --baseline-output "${FIXTURE_OUT}" \
  --kernel "${BUILD_DIR}/seedlab-kernel" \
  --seeds 29,31337

echo "[6/7] Generate and validate maximum-scale dense-event stress profile"
python3 "${ROOT}/tools/generate_stress.py" \
  --out "${STRESS_DIR}" --seed 20261211
python3 "${ROOT}/tools/acceptance.py" \
  --observations "${STRESS_DIR}/observations.csv" \
  --reference "${STRESS_DIR}/reference.csv" \
  --output-dir "${STRESS_OUT}" \
  --kernel "${BUILD_DIR}/seedlab-kernel" \
  --run-kernel \
  --time-limit 12 \
  --rss-limit-mib 384 \
  --report "${WORK_DIR}/stress-acceptance.json"

echo "[7/7] Check row-order invariance on stress profile"
python3 "${ROOT}/tools/check_order.py" \
  --observations "${STRESS_DIR}/observations.csv" \
  --reference "${STRESS_DIR}/reference.csv" \
  --baseline-output "${STRESS_OUT}" \
  --kernel "${BUILD_DIR}/seedlab-kernel" \
  --seeds 29

echo
echo "All seedlab verification stages passed."
echo "Reports: ${WORK_DIR}/fixture-acceptance.json and ${WORK_DIR}/stress-acceptance.json"
