#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."

make -j"${JOBS:-$(nproc)}"
./soil_carbon_diagnostic --selftest
python3 tools/acceptance.py \
  --binary ./soil_carbon_diagnostic \
  --bootstrap "${BOOTSTRAP:-400}" \
  --work "${WORK_DIR:-work/acceptance}" \
  --report "${REPORT:-work/acceptance/report.json}" \
  ${FORCE:+--force}

