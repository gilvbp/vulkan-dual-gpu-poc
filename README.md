# Dual-GPU Vulkan on Linux

GPU B renders an animated test pattern. GPU A receives each frame, copies it into a local image and can present it on Wayland. The application uses two independent `VkDevice` objects and three in-flight slots. The `cuda-nvlink` backend transfers pixels between the GPUs' local memory over NVLink. Four DMA-BUF paths use system RAM without a CPU pixel copy. The `host-visible` baseline uses two mapped buffers and `memcpy`.

**Results on two RTX 3090s.** In 3,000-frame 4K RGBA8 runs without presentation, `cuda-nvlink` averaged 2.12 ms of GPU copies, including 0.63 ms across the link. Pipelined throughput reached about 850 FPS in each direction. NVLink counters matched the frame payload exactly. In a separate 3,000-frame run from GPU 1 to GPU 0, native DMA-BUF averaged 3.85 ms of GPU copies. The shared allocation used the system heap. Counters showed PCIe traffic and no NVLink data increase. Short runs varied.\n\n[Technical report](docs/TRANSPORTE.md) · [Measurements](docs/medicoes.csv) · [Developer notes](CLAUDE.md) · [Follow-up frame generation research](https://github.com/gilvbp/linux-dual-gpu-research)

## Build on CachyOS or Arch Linux

Use a C++20 compiler with `std::format` support (GCC 13 or newer, for example), CMake 3.20+, Vulkan 1.3+ with synchronization2 and dynamic rendering, GLFW 3.4+ with Wayland support, glslc and libdrm headers. The test system runs Vulkan 1.4. The package queries below do not install or upgrade anything.

```bash
pacman -Q gcc cmake ninja pkgconf vulkan-headers vulkan-icd-loader vulkan-tools \
  vulkan-validation-layers glfw shaderc libdrm mesa
pkg-config --modversion vulkan glfw3 gbm libdrm
cmake -S . -B out/release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/release -j
ctest --test-dir out/release --output-on-failure
bin=./out/release/dual-gpu-poc
"$bin" --help
```

CMake compiles and embeds the shaders. It uses GBM 21.3+ when available and detects `nvml.h` and `libnvidia-ml` separately. Set `-DNVML_INCLUDE_DIR=/path/to/headers` to override the header location. Disable optional features with `-DPOC_ENABLE_GBM=OFF` or `-DPOC_ENABLE_NVML=OFF`. CMake builds `cuda-nvlink` when it finds `cuda.h` and the driver's `libcuda`. Neither nvcc nor the CUDA runtime is required. Use `-DPOC_ENABLE_CUDA=OFF` to disable it or `-DCUDA_INCLUDE_DIR=/path/to/headers` to locate the header. The PoC runs independently of LSFG.

## Select GPUs and run

```bash
"$bin" --probe
./scripts/diagnose.sh --width 3840 --height 2160

# Open a Wayland window on A with the frame ID in the upper left.
"$bin" --render-gpu 1 --present-gpu 0 --backend auto --frames 600 --present

# Replace these PCI addresses with the ones reported on your system.
"$bin" --render-gpu 0000:83:00.0 --present-gpu 0000:41:00.0 \
  --backend dmabuf-native --format rgba8 --width 3840 --height 2160 \
  --frames 3000 --benchmark --output reports/native-4k

# VRAM-only diagnostic. The driver returned an empty mask on the test system.
"$bin" --backend dmabuf-native --device-local-only --headless --validation --frames 8
```

Select GPUs by Vulkan index, full PCI address or deviceUUID. To run two logical devices on one card as a control, pass `--allow-same-gpu`. Neither `--probe` nor `--headless` requires a compositor. Presentation explicitly selects Wayland through GLFW, uses a FIFO swapchain and opens a window up to 1280×720. Set the transport resolution with `--width` and `--height`. A blit scales the image to the surface.

| Backend | Shared resource |
|---|---|
| `cuda-nvlink` | One `OPAQUE_FD` buffer in VRAM per card and a CUDA peer copy over NVLink |
| `dmabuf-native` | Image with a common non-linear modifier, preferring NVIDIA modifiers |
| `dmabuf-linear` | DRM image with an explicit linear modifier |
| `dmabuf-buffer` | Shared buffer with image-to-buffer and buffer-to-image copies |
| `gbm-dmabuf` | GBM buffer object with a negotiated modifier imported on both cards |
| `host-visible` | Two separate coherent buffers and a CPU copy |
| `auto` | First working backend in the order above, logging each attempt |

An explicitly selected backend fails if unavailable. Vulkan exporters try local memory first, then compatible non-local types. `--device-local-only` requires local exports and excludes GBM and the baseline. At startup, `cuda-nvlink` requires counters to confirm traffic from a test copy. If verification fails, `auto` proceeds to DMA-BUF. Check `detail` in the JSON for the selected types and heaps. Supported formats are `bgra8` (default), `rgba8`, `rgb10a2` and `rgba16f`.

## Validate data and synchronization

```bash
VK_LAYER_VALIDATE_SYNC=1 "$bin" --headless --backend dmabuf-native \
  --validation --checksum --width 653 --height 371 --frames 32
"$bin" --headless --backend dmabuf-buffer --sync cpu --checksum --frames 12
WSI=1 ./scripts/validate.sh
```

The pattern contains digits, a bit strip encoding the frame ID, gradients, moving lines and a one-pixel checkerboard. Run `--checksum` separately from benchmarks to read both images, compare every byte and verify the ID. Check the physical display for tearing. To diagnose semaphore issues, `--sync cpu` waits on B's fence even with DMA-BUF. `--sync sync-fd` requires external binary semaphores. The default `--sync auto` uses timeline semaphores for `cuda-nvlink`, SYNC_FD for DMA-BUF and fences for the baseline. For builds without CUDA, run `CUDA_BACKEND= ./scripts/validate.sh`.

## Simulate frame generation on the second GPU

`--round-trip N` sends one frame over NVLink and returns N marked copies from the second card to the game GPU. This isolates transport costs. **No interpolation or LSFG runs in this test.** The mode requires CUDA and accepts `rgba8` and `rgba16f`.

```bash
# --render-gpu renders and receives the results. --process-gpu stands in for the generator.
"$bin" --round-trip 2 --render-gpu 0 --process-gpu 1 --format rgba8 \
  --width 3840 --height 2160 --frames 2000 --benchmark --output reports/round-trip
"$bin" --round-trip 2 --format rgba8 --validation --checksum --frames 32
```

At 4K RGBA8 with N = 2, equivalent to 3× output, the measured overhead was 2.7 ms per real frame. See [details and limitations](docs/TRANSPORTE.md#ida-e-volta).

## Benchmark and verify reports

```bash
"$bin" --benchmark-all --format rgba8 --frames 120 --output reports/matrix
./scripts/check_reports.py --matrix reports/matrix.json
FRAMES=120 FORMAT=rgba8 WSI=1 ./scripts/benchmark.sh
./scripts/check_reports.py --matrix reports/rgba8-{headless,present}.json
```

`--benchmark` and `--benchmark-all` default to headless mode. Add `--present` to include the compositor. The matrix covers both directions at 1920×1080, 2560×1440 and 3840×2160. Select a backend to restrict the matrix. Each output prefix produces JSON and CSV files. Choose distinct prefixes to keep previous runs.

The matrix records backend failures in `error` and requires at least one success per direction and resolution. Validation errors also produce a nonzero exit status. The Python 3 script `check_reports.py` checks consistency between the files, percentiles, coverage and bandwidth. Scripts accept `BIN` and `REPORT_DIR`. Git ignores `reports/` and `out/`. See [measurement methods and limitations](docs/TRANSPORTE.md#como-ler-as-metricas).

