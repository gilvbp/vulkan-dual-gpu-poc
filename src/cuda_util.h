#pragma once
// Shared by the CUDA code paths only. Include after checking POC_CUDA.
#include "synchronization.h"
#include <cuda.h>
#include <algorithm>
#include <format>

inline constexpr auto opaqueMemory = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;

inline void cuCheck(CUresult r, const char* what) {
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
template <typename T, auto destroy> class CuOwned {
    CUcontext context{};
    T handle{};

  public:
    CuOwned() = default;
    CuOwned(const CuOwned&) = delete;
    CuOwned& operator=(const CuOwned&) = delete;
    ~CuOwned() {
        if (!handle || cuCtxPushCurrent(context) != CUDA_SUCCESS)
            return;
        destroy(handle);
        CUcontext old;
        cuCtxPopCurrent(&old);
    }
    operator T() const { return handle; }
    T* put(CUcontext c) {
        context = c;
        return &handle;
    }
};
// CUDA and Vulkan order devices independently. Only the UUID identifies the board.
inline CUdevice cudaDevice(const Device& d) {
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    vkGetPhysicalDeviceProperties2(d.gpu.phys, &props);
    int count = 0;
    cuCheck(cuDeviceGetCount(&count), "cuDeviceGetCount");
    for (int i = 0; i < count; ++i) {
        CUdevice device;
        CUuuid uuid;
        cuCheck(cuDeviceGet(&device, i), "cuDeviceGet");
        cuCheck(cuDeviceGetUuid(&uuid, device), "cuDeviceGetUuid");
        if (std::equal(id.deviceUUID, id.deviceUUID + VK_UUID_SIZE, reinterpret_cast<const uint8_t*>(uuid.bytes)))
            return device;
    }
    throw std::runtime_error(std::format("GPU{} is not visible to CUDA", d.gpu.index));
}
inline void enablePeer(CUcontext from, CUdevice fromDevice, CUcontext to, CUdevice toDevice) {
    int access = 0;
    cuCheck(cuDeviceCanAccessPeer(&access, fromDevice, toDevice), "cuDeviceCanAccessPeer");
    if (!access)
        throw std::runtime_error("CUDA peer access unavailable");
    Current current(from);
    auto r = cuCtxEnablePeerAccess(to, 0);
    if (r != CUDA_ERROR_PEER_ACCESS_ALREADY_ENABLED)
        cuCheck(r, "cuCtxEnablePeerAccess");
}
// Needs a current context on the GPU that owns the semaphore.
inline void importTimeline(const Device& d, Semaphore& timeline, CUexternalSemaphore* out) {
    createTimeline(d, timeline);
    auto fd = exportTimeline(d, timeline);
    CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC desc{};
    desc.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_TIMELINE_SEMAPHORE_FD;
    desc.handle.fd = fd.get();
    cuCheck(cuImportExternalSemaphore(out, &desc), "cuImportExternalSemaphore");
    fd.release(); // CUDA owns the descriptor only after success.
}
inline void cudaWait(CUexternalSemaphore sem, uint64_t value, CUstream stream) {
    CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS wait{};
    wait.params.fence.value = value;
    cuCheck(cuWaitExternalSemaphoresAsync(&sem, &wait, 1, stream), "cuWaitExternalSemaphoresAsync");
}
inline void cudaSignal(CUexternalSemaphore sem, uint64_t value, CUstream stream) {
    CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS signal{};
    signal.params.fence.value = value;
    cuCheck(cuSignalExternalSemaphoresAsync(&sem, &signal, 1, stream), "cuSignalExternalSemaphoresAsync");
}
// Releases Vulkan waiters if a failed stream never signals. Call after synchronizing that stream.
inline void rescueTimeline(const Device& d, VkSemaphore timeline, uint64_t last) noexcept {
    uint64_t reached = 0;
    if (vkGetSemaphoreCounterValue(d.vk, timeline, &reached) == VK_SUCCESS && reached < last) {
        VkSemaphoreSignalInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, timeline, last};
        vkSignalSemaphore(d.vk, &info);
    }
}
