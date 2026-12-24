#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
bin=${BIN:-./out/release/dual-gpu-poc}
export VK_LAYER_VALIDATE_SYNC=${VK_LAYER_VALIDATE_SYNC:-1}
dir=${REPORT_DIR:-reports}/validation
mkdir -p "$dir"
test_case() {
    local name="$1"
    shift
    local file="$dir/$name.log"
    if "$bin" --validation --checksum --frames "${CHECK_FRAMES:-8}" "$@" >"$file" 2>&1; then
        echo "$name $(grep '^PASS' "$file")"
    else
        tail -n 12 "$file" >&2
        return 1
    fi
}
# Set CUDA_BACKEND= (empty) for a build without CUDA or a machine without NVLink.
# Odd row widths catch incorrect assumptions about pitch. Force several slot reuses.
for b in 1 0; do
    a=$((1-b))
    pair=(--render-gpu "$b" --present-gpu "$a")
    for format in bgra8 rgba8 rgb10a2 rgba16f; do
        for backend in ${CUDA_BACKEND-cuda-nvlink} dmabuf-native dmabuf-buffer dmabuf-linear gbm-dmabuf host-visible; do
            test_case "$b-$a-$format-$backend" "${pair[@]}" --headless --width 653 --height 371 --format "$format" --backend "$backend"
        done
    done
    test_case "$b-$a-cpu" "${pair[@]}" --headless --backend dmabuf-buffer --sync cpu
    if [[ -n ${CUDA_BACKEND-cuda-nvlink} ]]; then
        test_case "$b-$a-cuda-cpu" "${pair[@]}" --headless --backend cuda-nvlink --sync cpu
        test_case "$b-$a-cuda-4k" "${pair[@]}" --headless --backend cuda-nvlink --format rgba8 --width 3840 --height 2160
    fi
    if [[ -n ${CUDA_BACKEND-cuda-nvlink} ]]; then
        trip=(--render-gpu "$b" --process-gpu "$a" --round-trip)
        test_case "$b-$a-trip-rgba8" "${trip[@]}" 2 --format rgba8 --width 653 --height 371
        test_case "$b-$a-trip-rgba16f" "${trip[@]}" 3 --format rgba16f --width 653 --height 371
        test_case "$b-$a-trip-4k" "${trip[@]}" 2 --format rgba8 --width 3840 --height 2160
    fi
    test_case "$b-$a-auto-4k" "${pair[@]}" --headless --format rgba8 --width 3840 --height 2160
    if [[ ${WSI:-0} == 1 ]]; then
        test_case "$b-$a-wayland" "${pair[@]}" --present --backend dmabuf-native
        if [[ -n ${CUDA_BACKEND-cuda-nvlink} ]]; then
            test_case "$b-$a-cuda-wayland" "${pair[@]}" --present --backend cuda-nvlink
        fi
    fi
    # Positive control for native modifier code. This is NOT a dual-GPU result.
    test_case "$b-native-control" --headless --render-gpu "$b" --present-gpu "$b" --allow-same-gpu --backend dmabuf-native
done
