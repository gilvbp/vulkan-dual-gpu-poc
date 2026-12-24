#pragma once
#include "gpu_select.h"
#include "options.h"

constexpr auto dmaHandle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
constexpr auto syncHandle = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
constexpr auto timelineHandle = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
struct Modifier {
    uint64_t value;
    uint32_t planes;
    VkFormatFeatureFlags features;
};
std::vector<Modifier> modifiers(const PhysicalGpuInfo&, VkFormat);
std::vector<Modifier> commonModifiers(const std::vector<Modifier>&, const std::vector<Modifier>&);
bool imageSupport(const PhysicalGpuInfo&, FrameSpec, Modifier, VkImageUsageFlags, bool exporting);
bool bufferSupport(const PhysicalGpuInfo&, VkBufferUsageFlags, bool exporting,
                   VkExternalMemoryHandleTypeFlagBits handle = dmaHandle);
bool syncSupport(const PhysicalGpuInfo&, bool exporting);
bool timelineSupport(const PhysicalGpuInfo&);
bool localSupport(const PhysicalGpuInfo&, FrameSpec, VkImageUsageFlags);
void probe(VkInstance, const std::vector<PhysicalGpuInfo>&, FrameSpec);
