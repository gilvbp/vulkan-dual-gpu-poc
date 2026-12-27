#pragma once
#include <vulkan/vulkan.h>
#include <vector>
#include <string>
#include <set>

struct QueueFamilySelection {
    uint32_t graphics = UINT32_MAX;
    uint32_t compute = UINT32_MAX;
    uint32_t present = UINT32_MAX;
};

struct PhysicalGpuInfo {
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties memProps{};
    QueueFamilySelection qf{};
    std::vector<VkQueueFamilyProperties> queues;
    unsigned index{};
    std::string uuid, driverUuid, pci, renderNode, driver;
    int64_t drmMajor = -1, drmMinor = -1;
    bool timeline = false, sync2 = false, dynamicRendering = false;
    std::set<std::string, std::less<>> extensions;
    bool has(const char* name) const { return extensions.contains(name); }
    bool dma() const {
        return has(VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME) && has(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
    }
    bool modifiers() const { return dma() && has(VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME); }
};
std::string version(uint32_t v);
class GpuSelect {
  public:
    static std::vector<PhysicalGpuInfo> enumerate(VkInstance instance);
    static int findDiscreteGpu(const std::vector<PhysicalGpuInfo>& gpus, int skipIndex = -1);
    static unsigned resolve(const std::vector<PhysicalGpuInfo>&, std::string);
};
