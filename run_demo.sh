#!/usr/bin/env bash
set -euo pipefail

python -m rootembed generate sample --out .
python -m rootembed parity --sample-root data/sample --out artifacts/parity_sample
python -m rootembed verify \
  --state artifacts/parity_sample/one_shot.npz \
  --old-embeddings model/old_embeddings.npz \
  --report artifacts/parity_sample/one_shot.report.json \
  --state-b artifacts/parity_sample/stage_b.npz \
  --output artifacts/parity_sample/verification.json
python -m pytest -q

if [[ "${RUN_FULL_BENCH:-0}" == "1" ]]; then
  python -m rootembed benchmark \
    --out artifacts/bench_full \
    --samples 12000 --length 512 \
    --old-vocab-size 3000 --new-words 2000 \
    --dim 64 --cleanup-data
fi
