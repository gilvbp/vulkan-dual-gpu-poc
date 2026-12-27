# Dual-GPU Vulkan on Linux · Developer context

Standalone notes for Claude or any technical assistant. `vulkan-dual-gpu-poc` uses C++20 and CMake. Branch `feature/vulkan-dmabuf-dual-gpu` started at `21203e6`. Commit `1ba79ca` contains the implementation and `988edcf` adds test scripts.

## Question and results

Can two GeForce RTX 3090s exchange rendered frames without CPU pixel copies? In the one-way test, B renders and A receives the frame, copies it to a local image and presents on Wayland. Only slot release allows B to write again. No frame returns to B. CUDA handles transport only. Frame generation and LSFG are outside this test.

**Counters confirmed VRAM-to-VRAM transfer over NVLink with `cuda-nvlink`.** At 4K RGBA8, the crossing took 0.63 ms and GPU copies totaled 2.12 ms. Vulkan DMA-BUF used RAM and PCIe with no measurable NVLink traffic despite NV4 topology and working P2P reads and writes. An earlier user benchmark on a different path reported 26.4 GB/s one way, 50.8 GB/s bidirectional and about 1.15 µs latency. This PoC measured 52 GB/s one way in isolation.

## Test host

- Arch Linux, kernel 7.4.0-3-cachyos, GNOME Shell and Mutter 51.2 on Wayland.
- Threadripper 7970X, Pro WS TRX50-SAGE WIFI, two RTX 3090 GA102 cards with 24 GiB each.
- Proprietary driver 621.73.07, Vulkan loader and headers 1.4.370, devices 1.4.371, validation 1.4.370, GLFW 3.5.1, Mesa GBM 26.3.3.
- GPU 0 at `0000:41:00.0` on `/dev/dri/renderD129`. GPU 1 at `0000:83:00.0` on `/dev/dri/renderD128`. Repeat `--probe` after configuration changes. Names and driverUUIDs match, deviceUUIDs differ.
- Vulkan reports two single-device groups. No shared group exists for `vkGetDeviceGroupPeerMemoryFeatures`.
- Leave the host unchanged. Do not alter drivers, kernel, DKMS, clocks, power profiles or compositor settings.

## Why the first approach failed

Commit `268838d` exported an optimally tiled image via `OPAQUE_FD`. Calling `vkGetMemoryFdPropertiesKHR` on it violates VUID 00674. Commit `1dab690` switched to an opaque buffer and reused the exported index and size. Opaque handles require matching deviceUUID and driverUUID. Matching indices alone cannot prove compatibility. Temporary import of the opaque timeline semaphore was also invalid. The historical logs do not establish an exact VkResult.

In `21203e6`, B copied an image to a coherent mapped buffer. A CPU `memcpy` moved pixels to another buffer on A for upload to a local image. The old render timing included the first GPU copy. The image was 1920×1080 and the window 1280×720. Do not cite the historical 16.5–17.3 ms CPU figures as 4K results.

## The import mask matters

Matching formats and modifiers are necessary. Check the actual exported FD to determine importability. Four formats each exposed six NVIDIA modifiers plus linear. Native modifiers required dedicated allocations. For B-local allocations, A returned `VK_SUCCESS` with zero FD memory type bits. Stop before allocating on A in that case. Use `--device-local-only` to exclude RAM fallback.

The successful 4K RGBA8 case used native DRM modifier `0x0300000000606015`, one plane, pitch 15360 and 35389440 bytes. B exported from a non-local heap with no property flags. A received `fdBits=0x11` and image requirements `0x3`, leaving `0x1`. **Reject a zero mask. Index zero is valid when bit zero is set.** The application does not map DMA-BUF memory. NVIDIA layout alone does not identify physical placement.

## Enabling NVLink

A need not import B's VRAM. Each card exports local memory via `OPAQUE_FD` to CUDA on that card. CUDA performs the peer copy. **Two Vulkan-exported buffers succeeded over PCIe at 8 GB/s. With native CUDA memory at one endpoint the transfer used NVLink at 52 GB/s.** Keep the staging buffer on A unless counters verify an alternative. Check the route at startup and shutdown. See [CUDA transport](docs/TRANSPORTE.md#nvlink-com-cuda).

## Round-trip simulation

`--round-trip N` sends one frame and returns N stand-ins without LSFG. CUDA accesses Vulkan images as arrays without image-buffer copies. Native CUDA memory at one endpoint was also required for NVLink with images. At 4K RGBA8 and N = 2, overhead was 2.7 ms per real frame with P99 around 3.1 ms. For `rgba16f` it was 5.0 ms. The test excludes LSFG, game rendering and presentation. See [results and limitations](docs/TRANSPORTE.md#ida-e-volta).

The proposed follow-up was a separate GPL lsfg-vk fork using this transport with images local to the generator. Do not copy GPL code into this PoC.

## Reference measurements

December 24, 2026. Each row covers 3,000 headless 3840×2160 RGBA8 frames. Directions use Vulkan indices. GPU copy time sums B's shared write and A's local copy using device-local timings. End-to-end timing spans frame preparation through observation of A's fence with three slots in flight.

| B → A | Backend | Mean copy | P95 | P99 | Mean end-to-end | FPS | PCIe Tx B / Rx A |
|---|---|---:|---:|---:|---:|---:|---:|
| 1 → 0 | dmabuf-native | 3.849 ms | 3.864 | 3.869 | 7.651 ms | 390.8 | 106.39 / 115.73 GB |
| 0 → 1 | dmabuf-native | 4.056 ms | 4.107 | 4.759 | 8.697 ms | 344.3 | 109.45 / 116.94 GB |
| 1 → 0 | dmabuf-buffer | 3.856 ms | 4.619 | 6.758 | 7.848 ms | 381.4 | 106.54 / 106.80 GB |
| 0 → 1 | dmabuf-buffer | 3.757 ms | 3.946 | 4.696 | 7.568 ms | 395.7 | 107.67 / 106.69 GB |

A separate `cuda-nvlink` session that day measured 2.128 ms of copies, 3.487 ms end to end and 858 FPS from 1 → 0. The reverse measured 2.124 ms, 3.528 ms and 848 FPS. NVLink Tx and Rx matched the 99.53 GB payload. GPU `83:00.0` uses PCIe x8 and `41:00.0` uses x16.

All four DMA-BUF runs showed **0 KiB additional NVLink traffic** in NVML. All four links per GPU also stayed at zero in `nvidia-smi nvlink -gt d`. Each run carried 99.53 GB of pixels. PCIe counters include protocol traffic and other processes. Nsight Systems was unavailable. Other configurations could behave differently.

In the short 120-frame matrix, 4K native copies reached 16.53 ms from 1 → 0 and 9.16 ms in reverse. Buffer took 3.70 and 3.73 ms. Runs immediately following `host-visible` can be slower. Prefer longer runs or one backend per invocation. Report variation without assuming its cause. The 1 → 0 baseline CPU `memcpy` took 15.86 ms at 1080p and 68.04 ms at 4K. The FIFO window downscaled 4K to 1280×720. Native 1 → 0 reached 138.9 FPS over 240 frames. The test did not measure scanout time.

The original 48 integrity cases covered five backends, four formats and both directions at 653×371, plus CPU synchronization, automatic 4K, Wayland and same-card controls. The headless and Wayland validation matrices each have 30 cases. Local raw files live in `reports/`. See the [full report](docs/TRANSPORTE.md).

## Code map

- `src/gpu_select.cpp`, `capabilities.cpp` and `device_group.cpp` discover devices, versions, promoted features, modifiers, memory and semaphore capabilities.
- `src/memory.cpp` handles RAII for FDs and handles, types, sizes, pitches and planes. Export with one modifier. Import the explicit MEMORY_PLANE layout. FD ownership passes to the driver only on successful import.
- `src/transport.cpp` implements `IFrameTransport`, native and linear DMA-BUF images, DMA-BUF buffers, dual GBM imports and the `host-visible` baseline. Resources persist across three slots.
- `src/cuda_transport.cpp` implements `cuda-nvlink` behind `POC_ENABLE_CUDA`, with one timeline semaphore per GPU and EXTERNAL ownership. `drain()` prevents indefinite waits on A after CUDA failure.
- `src/round_trip.cpp` implements `--round-trip`. It shares `src/cuda_util.h` with the CUDA backend.
- `src/synchronization.cpp` and `app.cpp` use synchronization2 submissions, FOREIGN_EXT across cards, GENERAL at image handoff and a temporary binary SYNC_FD per signal. The sync FD has copy semantics. Memory exchange occurs only during setup. Both fences must complete before reuse. Use `--sync cpu` for diagnostics.
- `src/device_b_render.cpp`, `shaders/pattern.frag` and `src/device_a_present.cpp` generate the pattern and present with FIFO. Before composition, `--checksum` compares B and A byte by byte, computes FNV-1a and checks frame ID bits.
- `src/benchmark.cpp` and `telemetry.cpp` use local timestamps, a monotonic clock, Vulkan memory budgets and NVML fields. GPU-wide counters may include other processes.

## Minimal reproduction

```bash
cmake -S . -B out/release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/release -j
ctest --test-dir out/release --output-on-failure
./scripts/diagnose.sh
WSI=1 ./scripts/validate.sh
FRAMES=120 FORMAT=rgba8 ./scripts/benchmark.sh
bin=./out/release/dual-gpu-poc
"$bin" --backend dmabuf-native --device-local-only --validation --headless --frames 8
"$bin" --render-gpu 0000:83:00.0 --present-gpu 0000:41:00.0 --backend dmabuf-native --format rgba8 --width 3840 --height 2160 --frames 3000 --benchmark --output reports/native
```

Expect VRAM-only `dmabuf-native` to fail explicitly on this driver. `--backend auto` succeeds through `cuda-nvlink`. Benchmarks default to headless operation. Add `--present` for display. Reverse the PCI addresses and repeat with `dmabuf-buffer` and `cuda-nvlink`. JSON and CSV reports include per-run metrics and errors for rejected paths.

## Open questions

Can this driver use the bridge through documented Vulkan-only mechanisms? Also test direct image access from `--round-trip` in `cuda-nvlink` to remove image-buffer copies costing roughly 0.7 ms per GPU at 4K. Check device groups, the actual FD mask, NVLink Tx/Rx and PCIe bytes first. Never force an index for an empty intersection or infer P2P from a backend name, bridge presence or FPS. Keep external API hypotheses separate from measured results.

See [discussion 550](https://github.com/PancakeTAS/lsfg-vk/discussions/550), the [dual-GPU fork](https://github.com/charlesarcher/lsfg-vk/tree/feat/dual-gpu), [upstream](https://lsfg-vk.dev/), [Vulkan handle compatibility](https://docs.vulkan.org/spec/latest/chapters/capabilities.html) and [NVML](https://docs.nvidia.com/deploy/nvml-api/latest/api/group__nvmlFieldValueEnums.html). This implementation is independent. Respect the licenses of all referenced projects.

