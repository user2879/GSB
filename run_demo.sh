#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$root"

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build -j"$(nproc)" >/dev/null
./build/gsb generate --profile smoke --out-dir data/smoke
./build/gsb run \
  --stream data/smoke/stream.gsbv \
  --reference data/smoke/reference.jsonl \
  --allowlist data/smoke/allowlist.jsonl \
  --out data/smoke/out \
  --io-chunk 7
printf '\nSummary:\n'
cat data/smoke/out/summary.json
