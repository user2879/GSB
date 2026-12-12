#!/usr/bin/env bash
# End-to-end acceptance harness for the GSB batched skinning kernel.
# Covers: element-wise accuracy (abs+rel), determinism across thread counts
# and vector sub-batches, weight classes, degenerate-vertex marking,
# throughput/latency tiers, skew penalty and peak RSS.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${ROOT}/build-rel/gsb"
WORK="${ROOT}/data/accept"
mkdir -p "${WORK}"

fail() { echo "ACCEPT FAIL: $*" >&2; exit 1; }
need() {
    local key="$1" line="$2"
    echo "${line}" | grep -q "${key}=" || fail "missing ${key} in: ${line}"
}
val() { echo "$2" | sed "s/.*$1=//; s/ .*//"; }

echo "== build =="
cmake -S "${ROOT}" -B "${ROOT}/build-rel" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "${ROOT}/build-rel" -j >/dev/null
ctest --test-dir "${ROOT}/build-rel" --output-on-failure

SMALL_R=120000
echo "== generate uniform + skewed f64 corpora =="
$BIN gen --rows "${SMALL_R}" --cols 192 --K 8 \
    "${WORK}/u8.m" "${WORK}/b8.v" "${WORK}/u8.r"
$BIN gen --rows "${SMALL_R}" --cols 192 --K 8 --skewed \
    "${WORK}/s8.m" "${WORK}/sb8.v" "${WORK}/s8.r"
$BIN gen --rows "${SMALL_R}" --cols 192 --K 64 \
    "${WORK}/u64.m" "${WORK}/b64.v" "${WORK}/u64.r"

echo "== requirements 1,7,8: values, classes, degenerate flags =="
for stem in u8 s8; do
    batch="${WORK}/b8.v"
    [ "${stem}" = "s8" ] && batch="${WORK}/sb8.v"
    out=$($BIN run --threads 16 "${WORK}/${stem}.m" "${batch}" \
        "${WORK}/${stem}.o")
    echo "${out}"
    ver=$($BIN verify "${WORK}/${stem}.m" "${batch}" \
        "${WORK}/${stem}.r" "${WORK}/${stem}.o")
    echo "${ver}"
    [ "$(val ok "${ver}")" = "1" ] || fail "verify ${stem}"
done

echo "== requirement 4: determinism over threads and sub-batches =="
det=$($BIN determinism "${WORK}/u8.m" "${WORK}/b8.v")
echo "${det}"
[ "$(val ok "${det}")" = "1" ] || fail "determinism K=8"
det64=$($BIN determinism "${WORK}/u64.m" "${WORK}/b64.v")
echo "${det64}"
[ "$(val ok "${det64}")" = "1" ] || fail "determinism K=64"

echo "== requirement 2/5: throughput, latency, RSS (tier 1) =="
bench8=$($BIN bench --threads 16 --warmups 2 --iters 5 \
    "${WORK}/u8.m" "${WORK}/b8.v")
echo "${bench8}"
need best_nnz_per_s "${bench8}"
tput8=$(val best_nnz_per_s "${bench8}")
awk "BEGIN{exit !(${tput8} >= 1.2e8)}" || fail "tier1 throughput ${tput8}"
rss8=$(val peak_rss_mib "${bench8}")
awk "BEGIN{exit !(${rss8} <= 320.0)}" || fail "tier1 RSS ${rss8}"

run8=$($BIN run --threads 16 "${WORK}/u8.m" "${WORK}/b8.v" "${WORK}/x.o")
lat8=$(val elapsed_s "${run8}")
awk "BEGIN{exit !(${lat8} <= 0.090)}" || fail "K=8 latency ${lat8}"

echo "== K=64 streaming path (memory bounded) =="
run64=$($BIN run-stream --threads 16 --tile-k 8 \
    "${WORK}/u64.m" "${WORK}/b64.v" "${WORK}/u64.s")
echo "${run64}"
lat64=$(val elapsed_s "${run64}")
awk "BEGIN{exit !(${lat64} <= 0.600)}" || fail "K=64 latency ${lat64}"
ver64=$($BIN verify-stream "${WORK}/u64.m" "${WORK}/b64.v" \
    "${WORK}/u64.r" "${WORK}/u64.s")
echo "${ver64}"
[ "$(val ok "${ver64}")" = "1" ] || fail "stream verify K=64"

# Requirement 5: time growth from 8 to 64 vectors must not exceed 11.2x.
awk "BEGIN{exit !((${lat64}/${lat8}) <= 8.0*1.4)}" \
    || fail "scaling factor ${lat64}/${lat8}"

echo "== requirement 3: skew throughput penalty <= 25% =="
bu=$($BIN bench --threads 16 --warmups 2 --iters 5 \
    "${WORK}/u8.m" "${WORK}/b8.v")
bs=$($BIN bench --threads 16 --warmups 2 --iters 5 \
    "${WORK}/s8.m" "${WORK}/sb8.v")
ru=$(val best_nnz_per_s "${bu}")
rs=$(val best_nnz_per_s "${bs}")
ratio=$(awk "BEGIN{printf \"%.4f\", ${rs}/${ru}}")
echo "skew/uniform throughput ratio = ${ratio}"
awk "BEGIN{exit !(${ratio} >= 0.75)}" || fail "skew penalty ${ratio}"

echo
echo "ALL ACCEPTANCE CHECKS PASSED"
