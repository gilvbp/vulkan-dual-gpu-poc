#pragma once
#include "gpu_select.h"
#include "util.h"
#include <utility>

template <typename T, auto destroy> class Owned {
    VkDevice device{};
    T handle{};

  public:
    Owned() = default;
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    Owned(Owned&& o) noexcept : device(o.device), handle(std::exchange(o.handle, T{})) {}
    ~Owned() {
        if (handle)
            destroy(device, handle, nullptr);
    }
    operator T() const { return handle; }
    T* put(VkDevice d) {
        device = d;
        return &handle;
    }
};
using Semaphore = Owned<VkSemaphore, vkDestroySemaphore>;
using Fence = Owned<VkFence, vkDestroyFence>;
using View = Owned<VkImageView, vkDestroyImageView>;
class Device {
  public:
    const PhysicalGpuInfo& gpu;
    VkDevice vk{};
    VkQueue queue{};
    uint32_t family{};
    explicit Device(const PhysicalGpuInfo& g) : gpu(g) {}
    Device(const Device&) = delete;
    void init(bool renderer, VkSurfaceKHR surface = {});
    ~Device() {
        if (vk)
            vkDestroyDevice(vk, nullptr);
    }
    template <class T> T proc(const char* name) const {
        auto fn = reinterpret_cast<T>(vkGetDeviceProcAddr(vk, name));
        if (!fn)
            throw std::runtime_error(std::string("missing device function ") + name);
        return fn;
    }
    double vramMiB() const;
};

inline constexpr VkImageSubresourceRange colorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
inline constexpr VkImageSubresourceLayers colorLayer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
inline constexpr auto transfer = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
inline constexpr auto readCopy = VK_ACCESS_2_TRANSFER_READ_BIT;
inline constexpr auto writeCopy = VK_ACCESS_2_TRANSFER_WRITE_BIT;
inline constexpr auto srcLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
inline constexpr auto dstLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
void imageBarrier(VkCommandBuffer, VkImage, VkImageLayout, VkImageLayout, VkPipelineStageFlags2, VkAccessFlags2,
                  VkPipelineStageFlags2, VkAccessFlags2, uint32_t from = VK_QUEUE_FAMILY_IGNORED,
                  uint32_t to = VK_QUEUE_FAMILY_IGNORED);
void bufferBarrier(VkCommandBuffer, VkBuffer, VkPipelineStageFlags2, VkAccessFlags2, VkPipelineStageFlags2,
                   VkAccessFlags2, uint32_t from = VK_QUEUE_FAMILY_IGNORED, uint32_t to = VK_QUEUE_FAMILY_IGNORED);
