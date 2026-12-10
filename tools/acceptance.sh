#!/usr/bin/env bash
# One-command acceptance for the reed canonical-start kernel.
# Builds (Release), runs GoogleTest, generates deterministic corpora with an
# independent oracle, and checks correctness / business states / the long-short
# ratio / 40M throughput+RSS / batch-splitting stability.
#
# Usage: tools/acceptance.sh [extra args forwarded to scripts/acceptance_check.py]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${ROOT}"

PYTHON="${PYTHON:-python3}"
echo "[acceptance] root=${ROOT} python=${PYTHON}"
exec "${PYTHON}" scripts/acceptance_check.py "$@"
