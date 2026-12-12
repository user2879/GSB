#!/usr/bin/env bash
# 一键演示：构建 -> 生成 edge 故障矩阵语料 -> 归档 -> 展示关键结论。
# 仅使用仓库自带生成器与二进制，不依赖外部数据。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${WORK_DIR:-/tmp/calbatch-demo}"
BUILD="${BUILD_DIR:-$ROOT/build}"

cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD" -j"$(nproc)"
python3 "$ROOT/tools/generate_corpus.py" --profile edge --work-dir "$WORK/corpus"

"$BUILD/calbatch_archive" \
  --input "$WORK/corpus/data" \
  --manifest "$WORK/corpus/ledger.tsv" \
  --out "$WORK/out" \
  --chunk-size 1MiB

echo
echo "===== 站点汇总 ====="
column -t -s$'\t' "$WORK/out/station_summary.tsv" | cut -c1-220
echo
echo "===== 差异明细（站/批/类型/动作） ====="
cut -f2,3,4,11 "$WORK/out/differences.tsv"
echo
echo "===== 分类条目 ====="
cut -f2,4,6,7,13,15 "$WORK/out/classifications.tsv"
echo
echo "完整产物: $WORK/out"
