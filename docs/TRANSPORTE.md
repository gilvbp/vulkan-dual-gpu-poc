# Frame transport between two RTX 3090 GPUs

**December 24, 2026.** DMA-BUF transferred frames without CPU `memcpy`. The fastest mean GPU copy totals in the 3,000-frame 4K runs were 3.85 ms from 1 to 0 and 3.76 ms from 0 to 1. The evidence points to RAM and PCIe. Importing the other GPU's VRAM failed even with NV4 active. The later [CUDA backend](#nvlink-com-cuda) used the NVLink bridge.

The [CSV](medicoes.csv) summarizes 35 runs with validation disabled, including means, aggregates and GPU copy percentiles. Local `reports/` files contain additional percentiles and allocation details. See the [README](../README.md) for reproduction steps.

## Test environment

`scripts/diagnose.sh` recorded Arch Linux, kernel 7.4.0-3-cachyos, GNOME Wayland, GNOME Shell and Mutter 51.2, Wayland 1.26.0, GLFW 3.5.1, Mesa GBM 26.3.3 and libdrm 2.4.134. The host used a Threadripper 7970X and Pro WS TRX50-SAGE WIFI. Release build with GCC 16.2.1 and CMake 4.5.2. Vulkan loader and headers 1.4.370, device API 1.4.371, proprietary driver 621.73.07.

| Vulkan index | PCI | Render node | VRAM | Group |
|---|---|---|---:|---:|
| 0 | `0000:41:00.0` | `/dev/dri/renderD129` | 24 GiB | 0 |
| 1 | `0000:83:00.0` | `/dev/dri/renderD128` | 24 GiB | 1 |

The probe checks deviceUUID, driverUUID, PCI and DRM major/minor numbers. Both cards report the same name and driverUUID but distinct deviceUUIDs. Each belongs to a separate group, ruling out [device-group peer memory](https://docs.vulkan.org/spec/latest/chapters/memory.html) on a single logical device. The PoC creates two independent logical devices.

## Earlier approaches

Git history showed that the old README described an intermediate design. The active loop in `21203e6` already used two host-visible buffers.

| Revision | Data path | Findings |
|---|---|---|
| `268838d` | Optimally tiled image exported through `VkExportMemoryAllocateInfo`, `vkGetMemoryFdKHR` and `OPAQUE_FD`, imported via `VkImportMemoryFdInfoKHR` | Besides the deviceUUID mismatch, querying `vkGetMemoryFdPropertiesKHR` for an opaque handle violates [VUID 00674](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetMemoryFdPropertiesKHR.html). |
| `1dab690` | Opaque buffer. A checked B's memory type bit and reused its index and size. | Matching physical device and driver identities remain mandatory even when reusing opaque FD parameters. Temporary timeline semaphore import also violates [VUID 03323](https://docs.vulkan.org/refpages/latest/refpages/source/VkImportSemaphoreFdInfoKHR.html). |
| `21203e6` | Image B → coherent readback → `memcpy` → A upload buffer → image A → swapchain | `HostVisibleTransport` preserves this baseline. The earlier version waited for the entire queue and used two slots. The current baseline shares the ring and renderer with the other tests. |

The [Vulkan compatibility tables](https://docs.vulkan.org/spec/latest/chapters/capabilities.html) require matching deviceUUID and driverUUID for opaque memory and semaphores. Logs do not establish exact historical VkResult values. The earlier 0.61 ms included both the clear and the buffer copy. Transport ran at 1920×1080 and presentation at 1280×720. The reported 16.5–17.3 ms CPU times apply to that setup.

## References and design decisions

[Discussion 550](https://github.com/PancakeTAS/lsfg-vk/discussions/550) covers NVIDIA import failures, round-trip costs and presenting on the processing device. The [fork guide](https://github.com/charlesarcher/lsfg-vk/blob/feat/dual-gpu/docs/Dual-GPU-Guide.md) returns frames to the application device. At the revision reviewed, the [layer](https://github.com/charlesarcher/lsfg-vk/blob/feat/dual-gpu/lsfg-vk-layer/src/swapchain.cpp) limits cross-device exchange to linear layouts and the [image abstraction](https://github.com/charlesarcher/lsfg-vk/blob/feat/dual-gpu/lsfg-vk-common/src/vulkan/image.cpp) handles modifiers and descriptors. That fork reports Mesa tests. This report covers two NVIDIA cards.

This independent PoC queries both cards and keeps the swapchain on A. It incorporates no code or shaders from the GPL-3.0-or-later fork or the [upstream project](https://lsfg-vk.dev/) whose site lists CC BY-NC-ND 4.0. It loads no DLL and runs no LSFG layer or frame interpolation.

## How transport works

1. B draws a full-screen triangle into an optimally tiled local image. The frame ID drives the colors, gradients, checkerboard, moving bars and seven-digit counter.
2. Match [DRM modifiers](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_image_drm_format_modifier.html) by format, value and plane count. Check `TRANSFER_DST` on B and `TRANSFER_SRC` on A separately, plus dimensions, tiling, handle type, compatibility and export/import support. GBM requires import on both cards. Request only the necessary usage flags.
3. The exporter requests one modifier at a time, checks the selected value and reads MEMORY_PLANE offsets and pitches. The importer receives an explicit layout with size, arrayPitch and depthPitch set to zero for a single 2D layer. Bind the dedicated allocation at offset zero and verify its size. Log alignment and planes. GBM checks the open node and requires all planes in one BO.
4. Each DMA-BUF import requires a nonzero `requirements.memoryTypeBits & fdProperties.memoryTypeBits`. Select an eligible type and release all attempted resources on failure. The driver takes ownership of the FD after successful import. Reuse three slots without exporting memory inside the loop.
5. B writes and releases ownership. A acquires the resource, copies it into a local image and releases it for reuse. Cross-GPU barriers use [FOREIGN_EXT](https://docs.vulkan.org/spec/latest/chapters/synchronization.html) with images in GENERAL at handoff. The same-GPU, same-driver control uses EXTERNAL. Data travels one way.
6. [SYNC_FD](https://docs.vulkan.org/refpages/latest/refpages/source/VkImportSemaphoreFdInfoKHR.html) carries a pending binary signal from B to A. Each wait consumes a temporary payload. One synchronization FD travels per frame. A value of −1 means already signaled. An observer waits for A's fence and confirms B's before releasing the slot. CPU mode waits for B before submitting A. Both devices wait idle at case shutdown.
7. For presentation, A blits to the Wayland FIFO swapchain. Acquisition semaphores belong to slots and presentation semaphores to swapchain images. Query presentation support, formats, usage and surface extent.

### Backend results

| Path | Cross-GPU result |
|---|---|
| `dmabuf-native` | Six common NVIDIA modifiers from `0x0300000000606015` to `0x0300000000606010` required dedicated memory. The first worked on the non-local heap with type 0 on both sides. |
| `dmabuf-linear` | DRM modifier 0. B used type 3 on the system heap and A used type 0. The application never mapped the memory. |
| `dmabuf-buffer` | Same types 3 and 0. Tightly packed data with `vkCmdCopyImageToBuffer` and `vkCmdCopyBufferToImage`. |
| `gbm-dmabuf` | Explicit BO modifier without render-target usage. Linear worked with type 0 on both GPUs. The other card rejected the local native BO. |
| `host-visible` | Separate coherent mappings of type 3 on both GPUs. Only this path copies pixels on the CPU. |
| `auto` | Selected native DMA-BUF in both directions during these tests. Selection follows priority and availability rather than measured speed. |

For native 4K RGBA8, B reported pitch 15,360, offset zero, allocation size 35,389,440 bytes and alignment 1,024. VRAM type 1 was exportable. On the other card `vkGetMemoryFdPropertiesKHR` succeeded with `fdBits=0`. The `--device-local-only` test exited cleanly with code 2 and zero validation errors. Type 1 worked with two VkDevice objects on one card. Exporting type 0 on non-local heap 1 yielded FD mask `0x11`. The image required `0x3`, leaving `0x1`, the valid bit for type 0. Never interpret an empty mask as index zero.

**Portability limits.** The DMA-BUF compatibility table imposes no UUID restriction. VUIDs [00668](https://docs.vulkan.org/refpages/latest/refpages/source/VkImportMemoryFdInfoKHR.html) and [00644](https://docs.vulkan.org/refpages/latest/refpages/source/VkMemoryAllocateInfo.html) still constrain the originating physical device and Vulkan-generated handles. Cross-device exchange remains experimental. Passing validation on driver 621.73.07 does not establish portable compliance or future support.

## Transport measurements

Each row covers 3,000 RGBA8 frames at 3840×2160 without presentation, checksums or validation. Times are in milliseconds and include warmup samples.

| B → A | Backend | Mean | Median | P95 | P99 | Min | Max |
|---|---|---:|---:|---:|---:|---:|---:|
| 1 → 0 | Native | 3.849 | 3.848 | 3.864 | 3.869 | 3.832 | 3.937 |
| 0 → 1 | Native | 4.056 | 4.030 | 4.107 | 4.759 | 4.020 | 7.146 |
| 1 → 0 | Buffer | 3.856 | 3.685 | 4.619 | 6.758 | 3.678 | 9.406 |
| 0 → 1 | Buffer | 3.757 | 3.699 | 3.946 | 4.696 | 3.695 | 10.237 |

| B → A | Backend | Setup ms | B write ms | A copy ms | End-to-end ms | FPS | Effective GB/s | CPU % of one core |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| 1 → 0 | Native | 7.51 | 2.439 | 1.409 | 7.651 | 390.81 | 12.97 | 81.79 |
| 0 → 1 | Native | 7.59 | 1.242 | 2.814 | 8.697 | 344.35 | 11.42 | 38.93 |
| 1 → 0 | Buffer | 11.43 | 2.504 | 1.352 | 7.848 | 381.41 | 12.65 | 88.40 |
| 0 → 1 | Buffer | 10.44 | 1.261 | 2.497 | 7.568 | 395.70 | 13.13 | 44.05 |

All four mean copy totals were below the experimental 5 ms threshold but exceeded the 3 and 2 ms targets. Several maxima exceeded 5 ms. Rendering the pattern took about 0.081 ms. Submissions, waits and telemetry still consumed CPU time. Reported local heap usage averaged 96.19 MiB per GPU.

### Short runs and baseline

Each cell averages 120 frames in milliseconds. The first four transport columns sum GPU copies. The last measures only CPU `memcpy`. These cover different stages.

| B → A | Resolution | Native | Linear | Buffer | GBM | Baseline CPU |
|---|---|---:|---:|---:|---:|---:|
| 1 → 0 | 1080p | 0.95 | 1.13 | 0.92 | 1.15 | 15.86 |
| 1 → 0 | 1440p | 1.71 | 2.02 | 1.67 | 2.03 | 27.93 |
| 1 → 0 | 2160p | 16.53 | 4.53 | 3.70 | 4.55 | 68.04 |
| 0 → 1 | 1080p | 1.01 | 1.35 | 0.92 | 1.36 | 15.79 |
| 0 → 1 | 1440p | 1.79 | 2.40 | 1.65 | 2.41 | 28.40 |
| 0 → 1 | 2160p | 9.16 | 5.41 | 3.73 | 5.41 | 68.32 |

Native varied most at 4K in the short matrix. The cause remains unknown. In the same 120-frame run from 1 to 0, mean time to A's fence was 88.21 ms for host-visible and 7.62 ms for buffer. Repeat in alternating order at fixed resolution while logging clocks and load without changing profiles.

### NVLink, PCIe and RAM

[nvidia-smi](https://docs.nvidia.com/deploy/nvidia-smi/) reported NV4, four active links at 14.062 GB/s per GPU and P2P reads and writes. Earlier user-supplied CUDA P2P tests were not repeated. Nsight Systems was unavailable on PATH.

[NVML fields](https://docs.nvidia.com/deploy/nvml-api/latest/api/group__nvmlFieldValueEnums.html) showed an NVLink Tx/Rx delta of **0 KiB** on both GPUs in every long DMA-BUF run. `nvidia-smi nvlink -gt d` also showed zero per link before and after. Each run carried 99.53 decimal GB. Native 1 → 0 recorded 106.39 GB PCIe output on B and 115.73 GB input on A. Buffer 1 → 0 recorded 106.54 and 106.80 GB. These counters and the non-local heap point to RAM and PCIe with no evidence of bridge traffic.

Per-GPU counters may include protocol overhead and other processes. A dedicated sampling thread keeps driver throughput queries out of the loop. The 32-bit PCIe fields allow correction for one wrap per nominal 50 ms interval. Long delays, multiple wraps or resets can affect estimates. Unavailable fields are omitted.

<a id="nvlink-com-cuda"></a>
### NVLink with CUDA

Each GPU exports local memory through `OPAQUE_FD` and imports it into CUDA **on the same card**, satisfying the UUID requirement. CUDA handles the peer copy.

`Image B → Vulkan buffer on B → NVLink → native CUDA buffer on A → Vulkan buffer on A → image A`

This driver required the native buffer on A. An isolated test copied a 4K frame 60 times in each direction.

| Source → destination | GB/s | Route observed in counters |
|---|---:|---|
| CUDA → CUDA | 52–53 | NVLink |
| Vulkan → CUDA | 52–53 | NVLink |
| CUDA → Vulkan | 52–53 | NVLink |
| Vulkan → Vulkan | 7.9–8.0 | PCIe |

The final case succeeds silently. We found no documentation explaining the route choice. The backend therefore checks NVLink counters against payload size at startup and shutdown. Without NVML it reports `unverified`.

Each card has one timeline semaphore. B signals n. CUDA on B waits for n and copies the data. CUDA on A waits for the copy event and signals n to A's Vulkan queue. The CPU only enqueues work. `--sync cpu` replaces this sequence with CPU waits.

Same-session runs of 3,000 4K RGBA8 frames without WSI. Mean durations and P99 are in milliseconds.

| B → A | Backend | B write | Crossing | A buffer | A copy | Sum | P99 | End-to-end | FPS |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 → 0 | cuda-nvlink | 0.705 | 0.635 | 0.088 | 0.699 | 2.128 | 2.337 | 3.487 | 858.2 |
| 0 → 1 | cuda-nvlink | 0.706 | 0.635 | 0.086 | 0.697 | 2.124 | 2.292 | 3.528 | 848.2 |
| 1 → 0 | dmabuf-buffer | 2.517 | – | – | 1.273 | 3.790 | 4.795 | 7.915 | 378.4 |
| 0 → 1 | dmabuf-buffer | 1.231 | – | – | 2.492 | 3.722 | 4.688 | 7.560 | 396.2 |

Both `cuda-nvlink` runs recorded 97,200,000 KiB on B Tx and A Rx, exactly matching the payload. Setup took about 220 ms versus 11 ms and required an extra buffer per slot on A.

**Run order.** In the 120-frame `--benchmark-all` matrix, 4K copy totals rose to 5.1–5.8 ms when `cuda-nvlink` followed `host-visible`. In isolation with the same frame count they were 2.1–2.2 ms. The baseline leaves the GPUs nearly idle. Memory clocks dropped to 810 MHz during the matrix. Low starting clocks could explain this change and the earlier short matrix with `dmabuf-native` first, but causality remains unproven. Use longer runs or one backend per invocation.

**PCIe width.** GPU `0000:83:00.0` runs at its port limit of x8 and `0000:41:00.0` at x16. This is consistent with about 2.5 ms on the former and 1.25 ms on the latter over RAM.

<a id="ida-e-volta"></a>
### Round-trip frame generation simulation

`--round-trip N` models a second GPU processing a game frame. The game GPU renders and sends one image. The other card returns N copies labeled with frame and output indices. No interpolation occurs.

`Game image → NVLink → processing staging buffer → processing image → N outputs → NVLink → game staging buffer → N game images`

Optimally tiled images use `OPAQUE_FD` locally. CUDA accesses them as arrays, avoiding the image-to-buffer transfers of `cuda-nvlink`. The same routing rule applies. An isolated 4K Vulkan image to remote CUDA memory took 0.63 ms over NVLink. Vulkan image to Vulkan image took 4.2 ms over PCIe.

Means in milliseconds for 2,000 real frames processed one at a time without WSI. Each direction includes the crossing and destination image write. Overhead is elapsed time less rendering and simulated generation, including waits and submissions.

| Game → processor | Frame | N | Send | Return | Overhead | P99 |
|---|---|---:|---:|---:|---:|---:|
| 0 → 1 | 4K rgba8 | 1 | 0.73 | 0.83 | 2.79 | 5.43 |
| 0 → 1 | 4K rgba8 | 2 | 0.72 | 1.43 | 2.74 | 3.15 |
| 0 → 1 | 4K rgba8 | 3 | 0.72 | 2.14 | 3.55 | 4.00 |
| 1 → 0 | 4K rgba8 | 1 | 0.84 | 0.72 | 2.87 | 5.77 |
| 1 → 0 | 4K rgba8 | 2 | 0.72 | 1.43 | 2.71 | 3.10 |
| 1 → 0 | 4K rgba8 | 3 | 0.72 | 2.18 | 3.58 | 4.05 |
| 0 → 1 | 1440p rgba8 | 2 | 0.33 | 0.64 | 1.44 | 1.65 |
| 0 → 1 | 1080p rgba8 | 2 | 0.19 | 0.37 | 1.01 | 1.24 |
| 0 → 1 | 4K rgba16f | 2 | 1.43 | 2.84 | 5.02 | 5.50 |

NVLink counters confirmed the full payload in both directions for every row. N = 1 varied more, with medians of 2.29 and 2.05 ms and P95 values of 4.67 and 5.29 ms. The cause remains unknown.

**Scope.** This test excludes LSFG processing time, real game load, presentation, frame pacing and overlapping real frames. It waits for all N outputs before releasing the first. A real layer could present each output as it arrives.

### Presentation and integrity

- With WSI enabled, all 48 synchronization and integrity cases in `scripts/validate.sh` passed at eight frames each. They covered four formats, five backends and both directions at 653×371, plus CPU, automatic 4K, Wayland and same-card controls. PCI selection also passed for 32 4K RGBA8 frames.
- Adding `cuda-nvlink` and round trips brought the WSI suite to 68 passing cases with zero validation errors. Fourteen backend cases covered four formats, 4K, `--sync cpu` and Wayland. Six round-trip cases covered `rgba8`, `rgba16f` and 4K in both directions. Every returned frame was checked byte for byte. Clang with AddressSanitizer and UndefinedBehaviorSanitizer passed 12 checksummed frames per mode with leak detection disabled.
- All 30 nine-frame Wayland cases passed with `VK_LAYER_KHRONOS_validation` and synchronization validation. A separate 240-frame native FIFO run from 1 to 0 transported 4K and presented at 1280×720. It averaged 138.91 FPS, 7.027 ms in acquire, 0.039 ms in present and 9.602 ms to the fence.
- FNV-1a checksums, byte comparisons and ID readback cover local images before presentation. They detect stale regions, data mismatches and incorrect pitch. They cannot verify physical output, post-composition tearing, HDR fidelity or photon latency. An outdated swapchain ends the case with its VkResult and requires a rerun.
- GCC Release and Clang Debug with AddressSanitizer and UndefinedBehaviorSanitizer passed all three CTest cases. Clang also checked the build without GBM and NVML. Shaders passed `spirv-val`. The Python checker verified JSON/CSV pairs, including the expected VRAM-only failure.

<a id="como-ler-as-metricas"></a>
## Interpreting the metrics

- `transport_setup_ms` covers one-time queries, attempts, allocations and exports/imports for three slots. Device and swapchain creation are excluded.
- `gpu_render_ms`, `gpu_b_pack_ms`, `gpu_a_local_copy_ms` and `gpu_blit_ms` use per-device, per-slot pools. After fence completion, each timestamp difference uses that queue's valid bits and device period. `gpu_transfer_ms` sums B and A durations for the same frame. Never subtract timestamps across GPUs. A's local copy includes reading the shared resource. These queries cannot isolate physical bus time.
- `sync_cpu_ms` covers SYNC_FD handoff or B's fence wait, including GPU time in the latter case. `slot_wait_ms` measures slot reuse delay. Only the baseline reports `cpu_copy_ms`.
- `end_to_end_ms` uses a monotonic clock from the start of B recording after slot acquisition until another thread observes A's fence. It includes queued work. `present_ms` measures CPU time in `vkQueuePresentKHR`. The compositor may display the image later.
- `throughput_fps` and `effective_gb_s` count each useful frame once over the full elapsed time. Different frames overlap. `instant_fps`, `instant_gb_s` and `completion_interval_ms` derive from observed completion intervals. Averaging reciprocals does not yield overall throughput.
- `process_cpu_pct` divides process CPU time by wall time. 100% means one core. `cpu_pct` and VRAM fields are periodic samples. VRAM uses the memory budget extension's heapUsage to estimate process-local memory use.
- Each series records count, mean, median, P95, P99, minimum and maximum with linear percentile interpolation. Setup time and overall throughput have count 1. Timings apply to this experiment.

