#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
bin=${BIN:-./out/release/dual-gpu-poc}
dir=${REPORT_DIR:-reports}
mkdir -p "$dir"
exec > >(tee "$dir/diagnostic.log") 2>&1
try() {
    printf '\n$ %s\n' "$*"
    "$@" || echo "indisponível (status $?)"
}
try date --iso-8601=seconds
try uname -srm
try grep '^PRETTY_NAME=' /etc/os-release
try grep -m1 '^model name' /proc/cpuinfo
try cat /sys/class/dmi/id/board_name
echo "XDG_SESSION_TYPE=${XDG_SESSION_TYPE:-} desktop=${XDG_CURRENT_DESKTOP:-} wayland=${WAYLAND_DISPLAY:-}"
try pacman -Q gnome-shell mutter wayland nvidia-utils vulkan-icd-loader vulkan-headers vulkan-validation-layers vulkan-tools glfw mesa libdrm
try cmake --version
try c++ --version
try glslc --version
try ls -l /dev/dri/by-path
try nvidia-smi --query-gpu=index,name,pci.bus_id,driver_version,memory.total,pcie.link.gen.max,pcie.link.width.max --format=csv
try nvidia-smi topo -m
try nvidia-smi topo -p2p r
try nvidia-smi topo -p2p w
try nvidia-smi nvlink -s
try nvidia-smi nvlink -gt d
try pkg-config --modversion gbm glfw3 vulkan
try ldd "$bin" | grep -E '(nvidia-ml|libgbm|vulkan|libglfw)' || true
try nsys --version
"$bin" --probe --validation "$@"
