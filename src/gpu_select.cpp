#include "gpu_select.h"
#include "util.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <iostream>

std::string version(uint32_t v) {
    return std::format("{}.{}.{}", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
}
static std::string uuidString(const uint8_t* bytes) {
    std::string s;
    for (unsigned i = 0; i < VK_UUID_SIZE; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            s += '-';
        s += std::format("{:02x}", bytes[i]);
    }
    return s;
}
std::vector<PhysicalGpuInfo> GpuSelect::enumerate(VkInstance instance) {
    uint32_t count = 0;
    vkCheck(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices count");
    if (!count)
        throw std::runtime_error("no Vulkan devices");
    std::vector<VkPhysicalDevice> devices(count);
    vkCheck(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
    std::vector<PhysicalGpuInfo> result(count);
    for (unsigned i = 0; i < count; ++i) {
        auto& g = result[i];
        auto phys = g.phys = devices[i];
        g.index = i;
        uint32_t n = 0;
        vkCheck(vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr),
                "vkEnumerateDeviceExtensionProperties count");
        std::vector<VkExtensionProperties> extensions(n);
        vkCheck(vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, extensions.data()),
                "vkEnumerateDeviceExtensionProperties");
        for (auto& x : extensions)
            g.extensions.insert(x.extensionName);
        vkGetPhysicalDeviceProperties(phys, &g.props);
        const auto api = g.props.apiVersion;
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDevicePCIBusInfoPropertiesEXT pci{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT};
        VkPhysicalDeviceDrmPropertiesEXT drm{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        auto chain = [&](auto& prop) {
            prop.pNext = p.pNext;
            p.pNext = &prop;
        };
        if (api >= VK_API_VERSION_1_2 || g.has(VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME))
            chain(driver);
        if (g.has(VK_EXT_PCI_BUS_INFO_EXTENSION_NAME))
            chain(pci);
        if (g.has(VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME))
            chain(drm);
        vkGetPhysicalDeviceProperties2(phys, &p);
        g.props = p.properties;
        g.uuid = uuidString(id.deviceUUID);
        g.driverUuid = uuidString(id.driverUUID);
        g.driver = std::format("{} {} (raw={})", driver.driverName, driver.driverInfo, g.props.driverVersion);
        if (g.has(VK_EXT_PCI_BUS_INFO_EXTENSION_NAME))
            g.pci =
                std::format("{:04x}:{:02x}:{:02x}.{:x}", pci.pciDomain, pci.pciBus, pci.pciDevice, pci.pciFunction);
        if (drm.hasRender) {
            g.drmMajor = drm.renderMajor;
            g.drmMinor = drm.renderMinor;
            g.renderNode = std::format("/dev/dri/renderD{}", drm.renderMinor);
        }
        VkPhysicalDeviceMemoryProperties2 mem{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        vkGetPhysicalDeviceMemoryProperties2(phys, &mem);
        g.memProps = mem.memoryProperties;
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        VkPhysicalDeviceSynchronization2Features sync{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
        VkPhysicalDeviceDynamicRenderingFeatures render{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        auto feature = [&](auto& f) {
            f.pNext = features.pNext;
            features.pNext = &f;
        };
        if (api >= VK_API_VERSION_1_2 || g.has(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME))
            feature(timeline);
        if (api >= VK_API_VERSION_1_3 || g.has(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))
            feature(sync);
        if (api >= VK_API_VERSION_1_3 || g.has(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME))
            feature(render);
        vkGetPhysicalDeviceFeatures2(phys, &features);
        g.timeline = timeline.timelineSemaphore;
        g.sync2 = sync.synchronization2;
        g.dynamicRendering = render.dynamicRendering;
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, nullptr);
        g.queues.resize(n);
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, g.queues.data());
        for (unsigned q = 0; q < n; ++q) {
            auto flags = g.queues[q].queueFlags;
            if ((flags & VK_QUEUE_GRAPHICS_BIT) && g.qf.graphics == UINT32_MAX)
                g.qf.graphics = q;
            if ((flags & VK_QUEUE_COMPUTE_BIT) && g.qf.compute == UINT32_MAX)
                g.qf.compute = q;
        }
        std::cout << std::format("GPU {} {} api={} driver={} PCI={} DRM={} ({}:{}) deviceUUID={} driverUUID={}\n",
                                 i, g.props.deviceName, version(api), g.driver, g.pci, g.renderNode, g.drmMajor,
                                 g.drmMinor, g.uuid, g.driverUuid);
    }
    return result;
}

unsigned GpuSelect::resolve(const std::vector<PhysicalGpuInfo>& list, std::string id) {
    unsigned index = 0;
    auto [end, err] = std::from_chars(id.data(), id.data() + id.size(), index);
    if (err == std::errc{} && end == id.data() + id.size() && index < list.size())
        return index;
    std::ranges::transform(id, id.begin(), [](unsigned char c) { return std::tolower(c); });
    if (id.size() == 16 && id.starts_with("0000"))
        id.erase(0, 4);
    for (unsigned i = 0; i < list.size(); ++i)
        if (!id.empty() && (list[i].pci == id || list[i].uuid == id))
            return i;
    throw std::runtime_error("GPU not found by index, PCI or UUID: " + id);
}

int GpuSelect::findDiscreteGpu(const std::vector<PhysicalGpuInfo>& gpus, int skipIndex) {
    for (int i = 0; i < static_cast<int>(gpus.size()); ++i) {
        if (i != skipIndex && gpus[i].props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
            return i;
    }
    return -1;
}
