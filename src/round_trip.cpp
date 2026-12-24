#include "round_trip.h"
#ifndef POC_CUDA
void roundTrip(const Device&, const Device&, unsigned, const Options&, Report&) {
    throw std::runtime_error("built without CUDA");
}
#else
#include "cuda_util.h"
#include "device_b_render.h"
#include "telemetry.h"
#include <iostream>
#include <memory>

namespace {
constexpr unsigned stampPixels = 8;
constexpr auto general = VK_IMAGE_LAYOUT_GENERAL;
constexpr auto external = VK_QUEUE_FAMILY_EXTERNAL;

struct Events {
    CuOwned<CUevent, cuEventDestroy> begin, end;
    void init(CUcontext c) {
        cuCheck(cuEventCreate(begin.put(c), CU_EVENT_DEFAULT), "cuEventCreate");
        cuCheck(cuEventCreate(end.put(c), CU_EVENT_DEFAULT), "cuEventCreate");
    }
    double ms() const {
        float value = 0;
        cuCheck(cuEventElapsedTime(&value, begin, end), "cuEventElapsedTime");
        return value;
    }
};
struct Timeline {
    Semaphore vk;
    CuOwned<CUexternalSemaphore, cuDestroyExternalSemaphore> cu;
};
struct Gpu {
    struct Context {
        CUdevice device{};
        CUcontext handle{};
        ~Context() {
            if (handle)
                cuDevicePrimaryCtxRelease(device);
        }
    };
    const Device& d;
    Context context; // Destroyed last.
    CuOwned<CUstream, cuStreamDestroy> send, land;
    Timeline ready, arrived; // ready: Vulkan to CUDA. arrived: CUDA to Vulkan.
    Events peer, local;
    uint64_t issued{};

    explicit Gpu(const Device& device) : d(device) {
        context.device = cudaDevice(d);
        cuCheck(cuDevicePrimaryCtxRetain(&context.handle, context.device), "cuDevicePrimaryCtxRetain");
        CUcontext c = context.handle;
        Current current(c);
        cuCheck(cuStreamCreate(send.put(c), CU_STREAM_NON_BLOCKING), "cuStreamCreate");
        cuCheck(cuStreamCreate(land.put(c), CU_STREAM_NON_BLOCKING), "cuStreamCreate");
        for (auto* t : {&ready, &arrived})
            importTimeline(d, t->vk, t->cu.put(c));
        peer.init(c);
        local.init(c);
    }
    void sync(CUstream stream) const noexcept {
        if (cuCtxPushCurrent(context.handle) != CUDA_SUCCESS)
            return;
        cuStreamSynchronize(stream);
        CUcontext old;
        cuCtxPopCurrent(&old);
    }
};

// Optimal-tiling image visible to Vulkan and to CUDA on the same GPU.
struct SharedImage {
    Resource vk;
    CuOwned<CUexternalMemory, cuDestroyExternalMemory> memory;
    CuOwned<CUmipmappedArray, cuMipmappedArrayDestroy> levels;
    CUarray array{};
    void init(const Gpu& gpu, FrameSpec s, VkImageUsageFlags usage) {
        vk.makeOpaqueImage(gpu.d, s, usage);
        auto fd = vk.exportFd(gpu.d);
        CUcontext c = gpu.context.handle;
        Current current(c);
        CUDA_EXTERNAL_MEMORY_HANDLE_DESC desc{};
        desc.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD;
        desc.handle.fd = fd.get();
        desc.size = vk.allocation;
        desc.flags = CUDA_EXTERNAL_MEMORY_DEDICATED;
        cuCheck(cuImportExternalMemory(memory.put(c), &desc), "cuImportExternalMemory");
        fd.release();
        CUDA_EXTERNAL_MEMORY_MIPMAPPED_ARRAY_DESC map{};
        map.arrayDesc.Width = s.width;
        map.arrayDesc.Height = s.height;
        map.arrayDesc.Format = s.pixelSize() == 8 ? CU_AD_FORMAT_HALF : CU_AD_FORMAT_UNSIGNED_INT8;
        map.arrayDesc.NumChannels = 4;
        map.arrayDesc.Flags = CUDA_ARRAY3D_SURFACE_LDST;
        map.numLevels = 1;
        cuCheck(cuExternalMemoryGetMappedMipmappedArray(levels.put(c), memory, &map),
                "cuExternalMemoryGetMappedMipmappedArray");
        cuCheck(cuMipmappedArrayGetLevel(&array, levels, 0), "cuMipmappedArrayGetLevel");
    }
};
struct Staging {
    CuOwned<CUdeviceptr, cuMemFree> memory;
    void init(const Gpu& gpu, FrameSpec s) {
        Current current(gpu.context.handle);
        cuCheck(cuMemAlloc(memory.put(gpu.context.handle), s.bytes()), "cuMemAlloc");
    }
};

// Vulkan image to native memory on the other GPU. Image to image would silently take PCIe.
void sendPeer(const Gpu& from, const SharedImage& src, const Gpu& to, const Staging& dst, FrameSpec s) {
    CUDA_MEMCPY3D_PEER copy{};
    copy.srcMemoryType = CU_MEMORYTYPE_ARRAY;
    copy.srcArray = src.array;
    copy.srcContext = from.context.handle;
    copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.dstDevice = dst.memory;
    copy.dstContext = to.context.handle;
    copy.dstPitch = copy.WidthInBytes = size_t(s.width) * s.pixelSize();
    copy.dstHeight = copy.Height = s.height;
    copy.Depth = 1;
    cuCheck(cuMemcpy3DPeerAsync(&copy, from.send), "cuMemcpy3DPeerAsync");
}
void landLocal(const Gpu& gpu, const Staging& src, const SharedImage& dst, FrameSpec s) {
    CUDA_MEMCPY2D copy{};
    copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.srcDevice = src.memory;
    copy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
    copy.dstArray = dst.array;
    copy.srcPitch = copy.WidthInBytes = size_t(s.width) * s.pixelSize();
    copy.Height = s.height;
    cuCheck(cuMemcpy2DAsync(&copy, gpu.land), "cuMemcpy2DAsync");
}
// Wait for Vulkan on `from`, cross the bridge, land on `to`, signal Vulkan there.
void enqueue(Gpu& from, Gpu& to, std::span<const SharedImage* const> src, std::span<const Staging> staging,
             std::span<const SharedImage* const> dst, FrameSpec s, uint64_t n) {
    {
        Current current(from.context.handle);
        cudaWait(from.ready.cu, n, from.send);
        cuCheck(cuEventRecord(from.peer.begin, from.send), "cuEventRecord");
        for (size_t k = 0; k < src.size(); ++k)
            sendPeer(from, *src[k], to, staging[k], s);
        cuCheck(cuEventRecord(from.peer.end, from.send), "cuEventRecord");
    }
    Current current(to.context.handle);
    cuCheck(cuStreamWaitEvent(to.land, from.peer.end, 0), "cuStreamWaitEvent");
    cuCheck(cuEventRecord(to.local.begin, to.land), "cuEventRecord");
    for (size_t k = 0; k < dst.size(); ++k)
        landLocal(to, staging[k], *dst[k], s);
    cuCheck(cuEventRecord(to.local.end, to.land), "cuEventRecord");
    cudaSignal(to.arrived.cu, n, to.land);
    to.issued = n;
}

struct Drain {
    Gpu &game, &worker;
    ~Drain() {
        game.sync(game.send);
        worker.sync(worker.land);
        rescueTimeline(worker.d, worker.arrived.vk, worker.issued);
        vkDeviceWaitIdle(worker.d.vk);
        worker.sync(worker.send);
        game.sync(game.land);
        rescueTimeline(game.d, game.arrived.vk, game.issued);
        vkDeviceWaitIdle(game.d.vk);
    }
};

std::array<unsigned char, stampPixels * 8> stampFor(unsigned frame, unsigned k) {
    std::array<unsigned char, stampPixels * 8> out{};
    for (unsigned i = 0; i < out.size(); ++i)
        out[i] = static_cast<unsigned char>(frame * 31 + k * 97 + i * 7);
    return out;
}
void discard(VkCommandBuffer cmd, VkImage image) {
    imageBarrier(cmd, image, VK_IMAGE_LAYOUT_UNDEFINED, dstLayout, transfer, writeCopy, transfer, writeCopy);
}
void copyImage(VkCommandBuffer cmd, VkImage src, VkImage dst, FrameSpec s) {
    VkImageCopy region{colorLayer, {}, colorLayer, {}, s.extent()};
    vkCmdCopyImage(cmd, src, srcLayout, dst, dstLayout, 1, &region);
}
void releaseWritten(VkCommandBuffer cmd, VkImage image, uint32_t family) {
    imageBarrier(cmd, image, dstLayout, general, transfer, writeCopy, 0, 0, family, external);
}
void acquire(VkCommandBuffer cmd, VkImage image, uint32_t family) {
    imageBarrier(cmd, image, general, srcLayout, 0, 0, transfer, readCopy, external, family);
}
void releaseRead(VkCommandBuffer cmd, VkImage image, uint32_t family) {
    imageBarrier(cmd, image, srcLayout, general, transfer, readCopy, 0, 0, family, external);
}
// Images first written by CUDA still need a defined layout and an owner.
void handOver(const Device& d, std::span<const SharedImage* const> images) {
    Commands c;
    c.init(d);
    auto cmd = c.begin();
    for (auto* image : images)
        imageBarrier(cmd, image->vk.image, VK_IMAGE_LAYOUT_UNDEFINED, general, 0, 0, 0, 0, d.family, external);
    c.submit();
    vkCheck(c.wait(), "vkWaitForFences hand over");
}
bool exportableImage(const Device& d, FrameSpec s, VkImageUsageFlags usage) {
    VkPhysicalDeviceExternalImageFormatInfo ext{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, nullptr,
                                                opaqueMemory};
    VkPhysicalDeviceImageFormatInfo2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
                                          &ext,
                                          s.format,
                                          VK_IMAGE_TYPE_2D,
                                          VK_IMAGE_TILING_OPTIMAL,
                                          usage};
    VkExternalImageFormatProperties props{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 result{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &props};
    return vkGetPhysicalDeviceImageFormatProperties2(d.gpu.phys, &info, &result) == VK_SUCCESS &&
           (props.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT);
}
} // namespace

void roundTrip(const Device& vg, const Device& vw, unsigned generated, const Options& o, Report& report) {
    const FrameSpec s = report.spec;
    if (vg.gpu.uuid == vw.gpu.uuid)
        throw std::runtime_error("--round-trip requires two GPUs");
    if (s.format != VK_FORMAT_R8G8B8A8_UNORM && s.format != VK_FORMAT_R16G16B16A16_SFLOAT)
        throw std::runtime_error("--round-trip requires --format rgba8 or rgba16f");
    if (s.width < 24 || s.height < 2)
        throw std::runtime_error("--round-trip requires at least 24x2");
    // The worker uses what a compute generator would need: sampled input and storage output.
    constexpr VkImageUsageFlags both = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    constexpr VkImageUsageFlags input = both | VK_IMAGE_USAGE_SAMPLED_BIT, output = both | VK_IMAGE_USAGE_STORAGE_BIT;
    for (auto* d : {&vg, &vw})
        if (!timelineSupport(d->gpu) || !exportableImage(*d, s, d == &vg ? both : input) ||
            !exportableImage(*d, s, d == &vg ? both : output))
            throw std::runtime_error(
                std::format("GPU{} cannot export OPAQUE_FD images and timeline semaphores", d->gpu.index));

    auto setup = Clock::now();
    cuCheck(cuInit(0), "cuInit");
    Gpu game(vg), worker(vw);
    enablePeer(game.context.handle, game.context.device, worker.context.handle, worker.context.device);
    enablePeer(worker.context.handle, worker.context.device, game.context.handle, game.context.device);
    SharedImage captured, received;
    captured.init(game, s, both);
    received.init(worker, s, input);
    std::vector<SharedImage> made(generated), returned(generated);
    std::vector<Staging> outbound(1), inbound(generated);
    outbound[0].init(worker, s);
    std::vector<const SharedImage*> madeList, returnedList;
    for (unsigned k = 0; k < generated; ++k) {
        made[k].init(worker, s, output);
        returned[k].init(game, s, both);
        inbound[k].init(game, s);
        madeList.push_back(&made[k]);
        returnedList.push_back(&returned[k]);
    }
    const SharedImage *capturedList[]{&captured}, *receivedList[]{&received};
    handOver(vw, receivedList);
    handOver(vg, returnedList);
    report.scalar("transport_setup_ms", elapsed(setup));
    report.detail = std::format("generated={} game[{}] worker[{}] + CUDA staging", generated, captured.vk.describe(vg),
                                received.vk.describe(vw));

    Renderer renderer;
    renderer.init(vg, s);
    std::vector<Resource> shown(generated), check(generated);
    Resource stamps, reference;
    stamps.makeBuffer(vw, stampPixels * 8 * generated,
                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
    for (auto& image : shown)
        image.makeImage(vg, s, both);
    if (o.checksum) {
        reference.makeBuffer(vg, s.bytes(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, false, nullptr, 0, true);
        for (auto& buffer : check)
            buffer.makeBuffer(vg, s.bytes(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, false, nullptr, 0, true);
    }
    Commands capture, process, compose;
    capture.init(vg);
    process.init(vw);
    compose.init(vg);
    Drain drain{game, worker};
    std::map<std::string, std::vector<double>> series;
    std::vector<unsigned char> expected(o.checksum ? s.bytes() : 0);
    std::cout << std::format("RUN GPU{} -> GPU{} -> GPU{} round-trip {}x{} {} {}\n", vg.gpu.index, vw.gpu.index,
                             vg.gpu.index, s.width, s.height, s.name(), report.detail)
              << std::flush;

    Telemetry counters(vg.gpu, vw.gpu);
    double cpu = processMs();
    Time start = Clock::now(), previous = start;
    for (unsigned n = 1; n <= o.frames; ++n) {
        Time begin = Clock::now();
        auto cmd = capture.begin();
        VkImage src = renderer.draw(cmd, 0, n);
        capture.stamp(1);
        discard(cmd, captured.vk.image);
        copyImage(cmd, src, captured.vk.image, s);
        releaseWritten(cmd, captured.vk.image, vg.family);
        capture.stamp(2);
        if (o.checksum)
            download(cmd, src, reference.buffer, s, true);
        capture.submit({}, {game.ready.vk, n});
        Time enqueueStart = Clock::now();
        enqueue(game, worker, capturedList, outbound, receivedList, s, n);
        double enqueueMs = elapsed(enqueueStart);

        // Stand-in for the generator: copy the input and mark each output with (frame, k).
        cmd = process.begin();
        for (unsigned k = 0; k < generated; ++k) {
            auto stamp = stampFor(n, k);
            vkCmdUpdateBuffer(cmd, stamps.buffer, k * stamp.size(), stamp.size(), stamp.data());
        }
        bufferBarrier(cmd, stamps.buffer, transfer, writeCopy, transfer, readCopy);
        acquire(cmd, received.vk.image, vw.family);
        for (unsigned k = 0; k < generated; ++k) {
            VkImage dst = made[k].vk.image;
            discard(cmd, dst);
            copyImage(cmd, received.vk.image, dst, s);
            imageBarrier(cmd, dst, dstLayout, dstLayout, transfer, writeCopy, transfer, writeCopy);
            VkBufferImageCopy region{k * VkDeviceSize(stampPixels) * 8, 0, 0, colorLayer, {0, 1, 0},
                                     {stampPixels, 1, 1}};
            vkCmdCopyBufferToImage(cmd, stamps.buffer, dst, dstLayout, 1, &region);
            releaseWritten(cmd, dst, vw.family);
        }
        releaseRead(cmd, received.vk.image, vw.family);
        // The next frame overwrites the stamps.
        bufferBarrier(cmd, stamps.buffer, transfer, readCopy, transfer, writeCopy);
        process.stamp(1);
        process.stamp(2);
        SemaphoreOp waitWorker{worker.arrived.vk, n};
        process.submit({&waitWorker, 1}, {worker.ready.vk, n});
        enqueueStart = Clock::now();
        enqueue(worker, game, madeList, inbound, returnedList, s, n);
        enqueueMs += elapsed(enqueueStart);

        // Same cost as blitting each generated frame into a swapchain image.
        cmd = compose.begin();
        for (unsigned k = 0; k < generated; ++k) {
            VkImage dst = shown[k].image;
            acquire(cmd, returned[k].vk.image, vg.family);
            discard(cmd, dst);
            copyImage(cmd, returned[k].vk.image, dst, s);
            imageBarrier(cmd, dst, dstLayout, srcLayout, transfer, writeCopy, transfer, readCopy);
            releaseRead(cmd, returned[k].vk.image, vg.family);
        }
        compose.stamp(1);
        compose.stamp(2);
        if (o.checksum)
            for (unsigned k = 0; k < generated; ++k)
                download(cmd, shown[k].image, check[k].buffer, s, true);
        SemaphoreOp waitGame{game.arrived.vk, n};
        compose.submit({&waitGame, 1});
        vkCheck(compose.wait(), "vkWaitForFences round trip");
        Time done = Clock::now();
        vkCheck(process.wait(), "vkWaitForFences worker");
        vkCheck(capture.wait(), "vkWaitForFences capture");

        auto [render, copy] = capture.times();
        double out, land, back, landBack;
        {
            Current current(game.context.handle);
            out = game.peer.ms();
            landBack = game.local.ms();
        }
        {
            Current current(worker.context.handle);
            land = worker.local.ms();
            back = worker.peer.ms();
        }
        double work = process.times()[0];
        series["gpu_render_ms"].push_back(render);
        series["gpu_capture_ms"].push_back(copy);
        series["send_peer_ms"].push_back(out);
        series["send_land_ms"].push_back(land);
        series["gpu_stand_in_ms"].push_back(work);
        series["return_peer_ms"].push_back(back);
        series["return_land_ms"].push_back(landBack);
        series["gpu_compose_ms"].push_back(compose.times()[0]);
        series["round_trip_copies_ms"].push_back(out + land + back + landBack);
        series["sync_cpu_ms"].push_back(enqueueMs);
        series["end_to_end_ms"].push_back(elapsed(begin, done));
        // Everything a second GPU adds, including waits and submissions.
        series["round_trip_overhead_ms"].push_back(elapsed(begin, done) - render - work);
        series["completion_interval_ms"].push_back(elapsed(previous, done));
        previous = done;
        if (o.checksum)
            for (unsigned k = 0; k < generated; ++k) {
                auto* pixels = static_cast<const unsigned char*>(reference.mapped);
                std::copy(pixels, pixels + s.bytes(), expected.begin());
                auto stamp = stampFor(n, k);
                std::copy_n(stamp.begin(), size_t(stampPixels) * s.pixelSize(),
                            expected.begin() + size_t(s.width) * s.pixelSize());
                verifyFrame(s, n, expected.data(), check[k].mapped);
            }
    }
    double total = elapsed(start);
    cpu = processMs() - cpu;
    counters.finish(report);
    for (auto& [name, values] : series)
        report.add(name, std::move(values));
    report.frames = o.frames;
    report.scalar("elapsed_ms", total);
    report.scalar("throughput_fps", o.frames * 1000. / total); // Real frames, one in flight.
    report.scalar("effective_gb_s", double(s.bytes()) * o.frames / total / 1e6);
    report.scalar("process_cpu_pct", 100. * cpu / total);

    double payload = double(s.bytes()) * o.frames / 1024;
    auto sent = report.metrics.find("b_nvlink_tx_kib"), received2 = report.metrics.find("a_nvlink_tx_kib");
    std::string link = "unverified";
    if (sent != report.metrics.end() && received2 != report.metrics.end()) {
        double ratio = std::min(sent->second.mean / payload, received2->second.mean / (payload * generated));
        report.scalar("nvlink_payload_ratio", ratio);
        link = nvlinkCarried(ratio, 1) ? "confirmed" : "NOT-CONFIRMED";
    }
    report.detail += " run NVLink=" + link;
    std::cout << std::format("NVLink {} for {:.0f} KiB sent and {:.0f} KiB returned\n", link, payload,
                             payload * generated);
    if (link == "NOT-CONFIRMED")
        throw std::runtime_error("round trip did not use NVLink in both directions");
    if (o.checksum)
        std::cout << "PASS " << o.frames << " frames\n";
    else
        for (auto& [name, m] : report.metrics)
            std::cout << std::format("  {} n={} mean={:.4f} median={:.4f} p95={:.4f} p99={:.4f} max={:.4f}\n", name,
                                     m.count, m.mean, m.median, m.p95, m.p99, m.maximum);
}
#endif
