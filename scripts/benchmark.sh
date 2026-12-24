#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
bin=${BIN:-./out/release/dual-gpu-poc}
dir=${REPORT_DIR:-reports}
frames=${FRAMES:-120}
fmt=${FORMAT:-rgba8}
mkdir -p "$dir"
snapshot() {
    if command -v nvidia-smi >/dev/null; then
        date --iso-8601=seconds
        nvidia-smi nvlink -gt d || true
    fi
}
matrix() {
    local mode=$1
    shift
    local prefix="$dir/$fmt-$mode"
    snapshot >"$prefix-before.txt"
    "$bin" --benchmark-all "--$mode" --format "$fmt" --frames "$frames" --output "$prefix" "$@" 2>&1 | tee "$prefix.log"
    snapshot >"$prefix-after.txt"
}
matrix headless "$@"
if [[ ${WSI:-0} == 1 ]]; then
    matrix present "$@"
fi
