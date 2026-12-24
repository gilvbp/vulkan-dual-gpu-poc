#include "cuda_transport.h"
#ifndef POC_CUDA
std::unique_ptr<IFrameTransport> createCudaTransport(const Device&, const Device&, FrameSpec) {
    throw std::runtime_error("built without CUDA");
}
#else
#include "telemetry.h"
#include <cuda.h>
#include <algorithm>
#include <format>
#include <iostream>

namespace {
constexpr auto opaqueMemory = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;

void cuCheck(CUresult r, const char* what) {
    if (r == CUDA_SUCCESS)
        return;
    const char* name = nullptr;
    cuGetErrorName(r, &name);
    throw std::runtime_error(std::format("{} failed with {} ({})", what, name ? name : "unknown", int(r)));
}

class Current {
  public:
    explicit Current(CUcontext c) { cuCheck(cuCtxPushCurrent(c), "cuCtxPushCurrent"); }
    Current(const Current&) = delete;
    ~Current() {
        CUcontext old;
        cuCtxPopCurrent(&old);
    }
};

// One GPU as seen by both APIs. An opaque FD never leaves the physical device that exported it.
struct Side {
    struct Slot {
        Resource shared;
        CUexternalMemory memory{};
        CUdeviceptr mapped{}, staging{};
        CUevent begin{}, end{};
    };
    const Device& d;
    CUdevice device{};
    CUcontext context{};
    CUstream stream{};
    Semaphore timeline;
    CUexternalSemaphore semaphore{};
    std::array<Slot, ringSize> slots;

    explicit Side(const Device& device) : d(device) {}
    Side(const Side&) = delete;

    void init(FrameSpec spec, VkBufferUsageFlags usage, bool staging) {
        findDevice();
        cuCheck(cuDevicePrimaryCtxRetain(&context, device), "cuDevicePrimaryCtxRetain");
        Current current(context);
        cuCheck(cuStreamCreate(&stream, CU_STREAM_NON_BLOCKING), "cuStreamCreate");
        importTimeline();
        for (auto& slot : slots) {
            slot.shared.handleType = opaqueMemory;
            slot.shared.makeBuffer(d, spec.bytes(), usage, false, true);
            auto fd = slot.shared.exportFd(d);
            CUDA_EXTERNAL_MEMORY_HANDLE_DESC desc{};
            desc.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD;
            desc.handle.fd = fd.get();
            desc.size = slot.shared.allocation;
            desc.flags = CUDA_EXTERNAL_MEMORY_DEDICATED;
            cuCheck(cuImportExternalMemory(&slot.memory, &desc), "cuImportExternalMemory");
            fd.release(); // CUDA owns the descriptor only after success.
            CUDA_EXTERNAL_MEMORY_BUFFER_DESC range{};
            range.size = spec.bytes();
            cuCheck(cuExternalMemoryGetMappedBuffer(&slot.mapped, slot.memory, &range),
                    "cuExternalMemoryGetMappedBuffer");
            if (staging)
                cuCheck(cuMemAlloc(&slot.staging, spec.bytes()), "cuMemAlloc");
            cuCheck(cuEventCreate(&slot.begin, CU_EVENT_DEFAULT), "cuEventCreate");
            cuCheck(cuEventCreate(&slot.end, CU_EVENT_DEFAULT), "cuEventCreate");
        }
    }
    ~Side() {
        if (!context)
            return;
        cuCtxPushCurrent(context);
        if (stream)
            cuStreamSynchronize(stream);
        for (auto& slot : slots) {
            if (slot.begin)
                cuEventDestroy(slot.begin);
            if (slot.end)
                cuEventDestroy(slot.end);
            if (slot.staging)
                cuMemFree(slot.staging);
            if (slot.mapped)
                cuMemFree(slot.mapped);
            if (slot.memory)
                cuDestroyExternalMemory(slot.memory);
        }
        if (semaphore)
            cuDestroyExternalSemaphore(semaphore);
        if (stream)
            cuStreamDestroy(stream);
        CUcontext old;
        cuCtxPopCurrent(&old);
        cuDevicePrimaryCtxRelease(device);
    }

  private:
    // CUDA and Vulkan order devices independently. Only the UUID identifies the board.
    void findDevice() {
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        vkGetPhysicalDeviceProperties2(d.gpu.phys, &props);
        int count = 0;
        cuCheck(cuDeviceGetCount(&count), "cuDeviceGetCount");
        for (int i = 0; i < count; ++i) {
            CUdevice candidate;
            CUuuid uuid;
            cuCheck(cuDeviceGet(&candidate, i), "cuDeviceGet");
            cuCheck(cuDeviceGetUuid(&uuid, candidate), "cuDeviceGetUuid");
            if (std::equal(id.deviceUUID, id.deviceUUID + VK_UUID_SIZE,
                           reinterpret_cast<const uint8_t*>(uuid.bytes))) {
                device = candidate;
                return;
            }
        }
        throw std::runtime_error(std::format("GPU{} is not visible to CUDA", d.gpu.index));
    }
    void importTimeline() {
        createTimeline(d, timeline);
        auto fd = exportTimeline(d, timeline);
        CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC desc{};
        desc.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_TIMELINE_SEMAPHORE_FD;
        desc.handle.fd = fd.get();
        cuCheck(cuImportExternalSemaphore(&semaphore, &desc), "cuImportExternalSemaphore");
        fd.release();
    }
};

// Vulkan B -> NVLink -> native CUDA memory on A -> Vulkan A.
// On driver 621.73.07 a copy between two Vulkan exports silently takes PCIe, hence the staging
// buffer: NVLink is used as soon as one end is a native CUDA allocation.
class CudaNvlinkTransport final : public IFrameTransport {
    FrameSpec spec;
    Side b, a;
    uint64_t last{};

    void copyAcross(unsigned i) {
        auto &from = b.slots[i], &to = a.slots[i];
        cuCheck(cuMemcpyPeerAsync(to.staging, a.context, from.mapped, b.context, spec.bytes(), b.stream),
                "cuMemcpyPeerAsync");
    }
    // The API reports success on either route, so ask the counters before accepting the backend.
    std::string preflight() {
        auto tx = nvlinkKib(b.d.gpu.pci), rx = nvlinkKib(a.d.gpu.pci);
        Current current(b.context);
        constexpr unsigned copies = 4;
        for (unsigned n = 0; n < copies; ++n)
            copyAcross(n % ringSize);
        cuCheck(cuStreamSynchronize(b.stream), "cuStreamSynchronize preflight");
        auto tx2 = nvlinkKib(b.d.gpu.pci), rx2 = nvlinkKib(a.d.gpu.pci);
        if (!tx || !rx || !tx2 || !rx2)
            return "unverified (no NVML counters)";
        double sent = tx2->at(0) - tx->at(0), received = rx2->at(1) - rx->at(1);
        double payload = double(spec.bytes()) * copies / 1024;
        std::clog << std::format("  NVLink preflight payload={:.0f} KiB B.tx={:.0f} A.rx={:.0f}\n", payload, sent,
                                 received);
        if (!nvlinkCarried(sent, payload) || !nvlinkCarried(received, payload))
            throw std::runtime_error(std::format(
                "peer copy did not use NVLink: payload={:.0f} KiB B.tx={:.0f} A.rx={:.0f}", payload, sent, received));
        return "confirmed";
    }

  public:
    CudaNvlinkTransport(const Device& vb, const Device& va, FrameSpec s) : spec(s), b(vb), a(va) {
        name = "cuda-nvlink";
        if (vb.gpu.uuid == va.gpu.uuid)
            throw std::runtime_error("cuda-nvlink requires two GPUs");
        for (auto* d : {&vb, &va})
            if (!bufferSupport(d->gpu, d == &vb ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                               true, opaqueMemory) ||
                !timelineSupport(d->gpu))
                throw std::runtime_error(
                    std::format("GPU{} cannot export OPAQUE_FD memory and timeline semaphores", d->gpu.index));
        cuCheck(cuInit(0), "cuInit");
        b.init(s, VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
        a.init(s, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
        int access = 0;
        cuCheck(cuDeviceCanAccessPeer(&access, b.device, a.device), "cuDeviceCanAccessPeer");
        if (!access)
            throw std::runtime_error("CUDA peer access unavailable");
        {
            Current current(b.context);
            auto r = cuCtxEnablePeerAccess(a.context, 0);
            if (r != CUDA_ERROR_PEER_ACCESS_ALREADY_ENABLED)
                cuCheck(r, "cuCtxEnablePeerAccess");
        }
        detail = std::format("OPAQUE_FD per GPU, CUDA peer copy, preflight NVLink={} B[{}] A[{} + CUDA staging]",
                             preflight(), b.slots[0].shared.describe(vb), a.slots[0].shared.describe(va));
    }
    bool timeline() const override { return true; }
    SemaphoreOp rendered(uint64_t value) const override { return {b.timeline, value}; }
    SemaphoreOp delivered(uint64_t value) const override { return {a.timeline, value}; }

    void send(VkCommandBuffer cmd, unsigned i, VkImage src, bool reuse) override {
        VkBuffer buf = b.slots[i].shared.buffer;
        if (reuse)
            bufferBarrier(cmd, buf, 0, 0, transfer, writeCopy, VK_QUEUE_FAMILY_EXTERNAL, b.d.family);
        download(cmd, src, buf, spec, false);
        bufferBarrier(cmd, buf, transfer, writeCopy, 0, 0, b.d.family, VK_QUEUE_FAMILY_EXTERNAL);
    }
    void peerCopy(unsigned i, uint64_t value, bool cpuSync) override {
        auto &from = b.slots[i], &to = a.slots[i];
        {
            Current current(b.context);
            if (!cpuSync) {
                CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS wait{};
                wait.params.fence.value = value;
                cuCheck(cuWaitExternalSemaphoresAsync(&b.semaphore, &wait, 1, b.stream),
                        "cuWaitExternalSemaphoresAsync");
            }
            cuCheck(cuEventRecord(from.begin, b.stream), "cuEventRecord");
            copyAcross(i);
            cuCheck(cuEventRecord(from.end, b.stream), "cuEventRecord");
        }
        Current current(a.context);
        cuCheck(cuStreamWaitEvent(a.stream, from.end, 0), "cuStreamWaitEvent");
        cuCheck(cuEventRecord(to.begin, a.stream), "cuEventRecord");
        cuCheck(cuMemcpyDtoDAsync(to.mapped, to.staging, spec.bytes(), a.stream), "cuMemcpyDtoDAsync");
        cuCheck(cuEventRecord(to.end, a.stream), "cuEventRecord");
        if (cpuSync) {
            cuCheck(cuStreamSynchronize(a.stream), "cuStreamSynchronize");
            return;
        }
        CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS signal{};
        signal.params.fence.value = value;
        cuCheck(cuSignalExternalSemaphoresAsync(&a.semaphore, &signal, 1, a.stream),
                "cuSignalExternalSemaphoresAsync");
        last = value;
    }
    void receive(VkCommandBuffer cmd, unsigned i, VkImage dst) override {
        VkBuffer buf = a.slots[i].shared.buffer;
        bufferBarrier(cmd, buf, 0, 0, transfer, readCopy, VK_QUEUE_FAMILY_EXTERNAL, a.d.family);
        upload(cmd, buf, dst, spec);
        bufferBarrier(cmd, buf, transfer, readCopy, 0, 0, a.d.family, VK_QUEUE_FAMILY_EXTERNAL);
    }
    std::array<double, 2> peerTimes(unsigned i) const override {
        std::array<double, 2> out{};
        const Side* sides[]{&b, &a};
        for (int n = 0; n < 2; ++n) {
            Current current(sides[n]->context);
            float ms = 0;
            cuCheck(cuEventElapsedTime(&ms, sides[n]->slots[i].begin, sides[n]->slots[i].end), "cuEventElapsedTime");
            out[n] = ms;
        }
        return out;
    }
    // A failed stream would never signal A, and vkDeviceWaitIdle would then block forever.
    void drain() noexcept override {
        for (auto* side : {&b, &a})
            if (cuCtxPushCurrent(side->context) == CUDA_SUCCESS) {
                cuStreamSynchronize(side->stream);
                CUcontext old;
                cuCtxPopCurrent(&old);
            }
        uint64_t reached = 0;
        if (vkGetSemaphoreCounterValue(a.d.vk, a.timeline, &reached) == VK_SUCCESS && reached < last) {
            VkSemaphoreSignalInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, a.timeline, last};
            vkSignalSemaphore(a.d.vk, &info);
        }
    }
};
} // namespace

std::unique_ptr<IFrameTransport> createCudaTransport(const Device& b, const Device& a, FrameSpec s) {
    return std::make_unique<CudaNvlinkTransport>(b, a, s);
}
#endif
