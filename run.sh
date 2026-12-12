#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
binary="$root/build/cosmic_rate"

if [[ ! -x "$binary" ]]; then
  cmake -S "$root" -B "$root/build" -DCMAKE_BUILD_TYPE=Release
  cmake --build "$root/build" --parallel
fi

if [[ $# -gt 0 ]]; then
  exec "$binary" "$@"
fi

smoke="$root/data/smoke"
if [[ ! -f "$smoke/windows.csv" || ! -f "$smoke/events.csv" || ! -f "$smoke/reference.csv" ]]; then
  python3 "$root/tools/generate_ledger.py" \
    --out "$smoke" --events 20000 --windows 180 --window-seconds 60 \
    --unit-mode mixed --seed 20261212 >/dev/null
  python3 "$root/tools/make_reference.py" \
    --windows "$smoke/windows.csv" --events "$smoke/events.csv" \
    --out "$smoke/reference.csv"
fi

exec "$binary" \
  --windows "$smoke/windows.csv" \
  --events "$smoke/events.csv" \
  --reference "$smoke/reference.csv" \
  --out "$root/out"
