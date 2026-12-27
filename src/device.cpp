#include "device.h"
#include <cmath>
#include <iostream>

void Device::init(bool renderer, VkSurfaceKHR surface) {
    if (gpu.props.apiVersion < VK_API_VERSION_1_3 || !gpu.sync2 || (renderer && !gpu.dynamicRendering))
        throw std::runtime_error("requires Vulkan 1.3, synchronization2 and dynamic rendering on B");
    family = gpu.qf.graphics;
    if (surface) {
        family = UINT32_MAX;
        for (unsigned i = 0; i < gpu.queues.size(); ++i) {
            VkBool32 present = VK_FALSE;
            vkCheck(vkGetPhysicalDeviceSurfaceSupportKHR(gpu.phys, i, surface, &present),
                    "vkGetPhysicalDeviceSurfaceSupportKHR");
            if (present && (gpu.queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                family = i;
                break;
            }
        }
    }
    if (family == UINT32_MAX)
        throw std::runtime_error("no compatible graphics/present queue");
    float priority = 1.0f;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
    std::vector<const char*> exts;
    if (surface)
        exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (gpu.has(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME))
        exts.push_back(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
    if (gpu.dma()) {
        exts.push_back(VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
        if (gpu.modifiers())
            exts.push_back(VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
    }
    for (auto name : {VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
                      VK_EXT_MEMORY_BUDGET_EXTENSION_NAME})
        if (gpu.has(name))
            exts.push_back(name);
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
                                                       nullptr, gpu.timeline};
    VkPhysicalDeviceVulkan13Features features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &timeline};
    features.synchronization2 = true;
    features.dynamicRendering = renderer;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &q;
    info.enabledExtensionCount = exts.size();
    info.ppEnabledExtensionNames = exts.data();
    vkCheck(vkCreateDevice(gpu.phys, &info, nullptr, &vk), "vkCreateDevice");
    vkGetDeviceQueue(vk, family, 0, &queue);
}
double Device::vramMiB() const {
    if (!gpu.has(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
        return NAN;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget};
    vkGetPhysicalDeviceMemoryProperties2(gpu.phys, &p);
    double sum = 0;
    for (unsigned i = 0; i < p.memoryProperties.memoryHeapCount; ++i)
        if (p.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            sum += budget.heapUsage[i];
    return sum / 1048576.;
}
void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
                  VkPipelineStageFlags2 src, VkAccessFlags2 read, VkPipelineStageFlags2 dst, VkAccessFlags2 write,
                  uint32_t from, uint32_t to) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                            nullptr,
                            src,
                            read,
                            dst,
                            write,
                            oldLayout,
                            newLayout,
                            from,
                            to,
                            image,
                            colorRange};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}
void bufferBarrier(VkCommandBuffer cmd, VkBuffer buffer, VkPipelineStageFlags2 src, VkAccessFlags2 read,
                   VkPipelineStageFlags2 dst, VkAccessFlags2 write, uint32_t from, uint32_t to) {
    VkBufferMemoryBarrier2 b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                             nullptr,
                             src,
                             read,
                             dst,
                             write,
                             from,
                             to,
                             buffer,
                             0,
                             VK_WHOLE_SIZE};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}
