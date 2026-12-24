#pragma once
#include "device.h"
#include "capabilities.h"
#include <unistd.h>

class Fd {
    int fd;

  public:
    explicit Fd(int f = -1) : fd(f) {}
    Fd(const Fd&) = delete;
    Fd(Fd&& o) noexcept : fd(o.release()) {}
    ~Fd() {
        if (fd >= 0)
            ::close(fd);
    }
    int get() const { return fd; }
    int release() { return std::exchange(fd, -1); }
};
uint32_t memoryType(const VkPhysicalDeviceMemoryProperties&, uint32_t mask, VkMemoryPropertyFlags required,
                    VkMemoryPropertyFlags preferred = 0);
struct Layout {
    Modifier mod{};
    std::array<VkSubresourceLayout, 4> planes{};
    VkDeviceSize size{};
    void check(FrameSpec) const;
};

// Destruction order: unmap, destroy the bound object, then free memory.
class Resource {
    VkDevice device{};
    Owned<VkDeviceMemory, vkFreeMemory> memory;
    void allocate(const Device&, VkMemoryRequirements, VkMemoryPropertyFlags required,
                  VkMemoryPropertyFlags preferred, bool exporting, Fd* fd, VkDeviceSize size);

  public:
    Owned<VkImage, vkDestroyImage> image;
    Owned<VkBuffer, vkDestroyBuffer> buffer;
    VkDeviceSize allocation{};
    uint32_t typeIndex{};
    std::string describe(const Device&) const;
    void* mapped{};
    ~Resource() {
        if (mapped)
            vkUnmapMemory(device, memory);
    }
    VkExternalMemoryHandleTypeFlagBits handleType = dmaHandle; // For export. Imports are DMA_BUF.
    VkMemoryPropertyFlags exportFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    void makeImage(const Device&, FrameSpec, VkImageUsageFlags, Layout* layout = nullptr, Fd* imported = nullptr);
    // Optimal tiling, device-local, exportable as OPAQUE_FD to an API on the same GPU.
    void makeOpaqueImage(const Device&, FrameSpec, VkImageUsageFlags);
    void makeBuffer(const Device&, VkDeviceSize, VkBufferUsageFlags, bool host, bool exporting = false,
                    Fd* imported = nullptr, VkDeviceSize size = 0, bool cached = false);
    Fd exportFd(const Device&) const;
};
void download(VkCommandBuffer, VkImage, VkBuffer, FrameSpec, bool host);
void upload(VkCommandBuffer, VkBuffer, VkImage, FrameSpec);
