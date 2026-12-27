#include "capabilities.h"
#include "device_group.h"
#include <drm_fourcc.h>
#include <algorithm>
#include <format>
#include <iostream>

std::vector<Modifier> modifiers(const PhysicalGpuInfo& g, VkFormat fmt) {
    if (!g.has(VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME))
        return {};
    VkDrmFormatModifierPropertiesListEXT list{VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
    VkFormatProperties2 p{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &list};
    vkGetPhysicalDeviceFormatProperties2(g.phys, fmt, &p);
    std::vector<VkDrmFormatModifierPropertiesEXT> mods(list.drmFormatModifierCount);
    list.pDrmFormatModifierProperties = mods.data();
    vkGetPhysicalDeviceFormatProperties2(g.phys, fmt, &p);
    std::vector<Modifier> out;
    for (auto& m : mods)
        out.push_back({m.drmFormatModifier, m.drmFormatModifierPlaneCount, m.drmFormatModifierTilingFeatures});
    return out;
}
std::vector<Modifier> commonModifiers(const std::vector<Modifier>& b, const std::vector<Modifier>& a) {
    std::vector<Modifier> out;
    for (auto& m : b) {
        if (m.value == DRM_FORMAT_MOD_INVALID || !m.planes || m.planes > 4 ||
            !(m.features & VK_FORMAT_FEATURE_TRANSFER_DST_BIT))
            continue;
        for (auto& n : a)
            if (m.value == n.value && m.planes == n.planes && (n.features & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) {
                out.push_back(m);
                break;
            }
    }
    std::ranges::stable_sort(out, {}, [](auto m) {
        return m.value == DRM_FORMAT_MOD_LINEAR ? 2 : (m.value >> 56) == DRM_FORMAT_MOD_VENDOR_NVIDIA ? 0 : 1;
    });
    return out;
}
static bool external(const VkExternalMemoryProperties& p, bool exporting,
                     VkExternalMemoryHandleTypeFlagBits handle = dmaHandle) {
    auto f = p.externalMemoryFeatures;
    std::clog << std::format(
        " EXPORTABLE={} IMPORTABLE={} DEDICATED_ONLY={} compatibleHandleTypes={:#x} exportFromImported={:#x}\n",
        bool(f & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT), bool(f & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT),
        bool(f & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT), p.compatibleHandleTypes,
        p.exportFromImportedHandleTypes);
    return (p.compatibleHandleTypes & handle) && (f & (exporting ? VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT
                                                                    : VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT));
}

static bool fits(FrameSpec s, const VkImageFormatProperties& p) {
    return p.maxExtent.width >= s.width && p.maxExtent.height >= s.height &&
           (p.sampleCounts & VK_SAMPLE_COUNT_1_BIT) && s.bytes() <= p.maxResourceSize;
}
bool imageSupport(const PhysicalGpuInfo& g, FrameSpec s, Modifier m, VkImageUsageFlags usage, bool exporting) {
    if (!g.modifiers())
        return false;
    VkPhysicalDeviceImageDrmFormatModifierInfoEXT drm{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT};
    drm.drmFormatModifier = m.value;
    drm.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkPhysicalDeviceExternalImageFormatInfo ext{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, &drm,
                                                dmaHandle};
    VkPhysicalDeviceImageFormatInfo2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
                                          &ext,
                                          s.format,
                                          VK_IMAGE_TYPE_2D,
                                          VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
                                          usage};
    VkExternalImageFormatProperties props{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 result{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &props};
    VkResult r = vkGetPhysicalDeviceImageFormatProperties2(g.phys, &info, &result);
    std::clog << std::format("GPU{} DMA_BUF DRM {} {}x{} mod={:#018x} planes={} features={:#x} usage={:#x} "
                             "vkGetPhysicalDeviceImageFormatProperties2 VkResult={} fits={}",
                             g.index, s.name(), s.width, s.height, m.value, m.planes, m.features, usage, int(r),
                             fits(s, result.imageFormatProperties));
    return external(props.externalMemoryProperties, exporting) && r == VK_SUCCESS &&
           fits(s, result.imageFormatProperties);
}
bool localSupport(const PhysicalGpuInfo& g, FrameSpec s, VkImageUsageFlags usage) {
    VkPhysicalDeviceImageFormatInfo2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
                                          nullptr,
                                          s.format,
                                          VK_IMAGE_TYPE_2D,
                                          VK_IMAGE_TILING_OPTIMAL,
                                          usage};
    VkImageFormatProperties2 result{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
    VkResult r = vkGetPhysicalDeviceImageFormatProperties2(g.phys, &info, &result);
    std::clog << std::format("GPU{} optimal {} {}x{} usage={:#x} VkResult={} fits={}\n", g.index, s.name(), s.width,
                             s.height, usage, int(r), fits(s, result.imageFormatProperties));
    return r == VK_SUCCESS && fits(s, result.imageFormatProperties);
}
bool bufferSupport(const PhysicalGpuInfo& g, VkBufferUsageFlags usage, bool exporting,
                   VkExternalMemoryHandleTypeFlagBits handle) {
    if (handle == dmaHandle ? !g.dma() : !g.has(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME))
        return false;
    VkPhysicalDeviceExternalBufferInfo info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, nullptr, 0,
                                            usage, handle};
    VkExternalBufferProperties props{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(g.phys, &info, &props);
    std::clog << std::format("GPU{} {} buffer usage={:#x}", g.index,
                             handle == dmaHandle ? "DMA_BUF" : "OPAQUE_FD", usage);
    return external(props.externalMemoryProperties, exporting, handle);
}
static bool semaphore(const PhysicalGpuInfo& g, VkExternalSemaphoreHandleTypeFlagBits type, bool exporting,
                      bool timeline = false) {
    VkSemaphoreTypeCreateInfo kind{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkPhysicalDeviceExternalSemaphoreInfo info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
                                               timeline ? &kind : nullptr,
                                               type};
    VkExternalSemaphoreProperties props{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    vkGetPhysicalDeviceExternalSemaphoreProperties(g.phys, &info, &props);
    auto f = props.externalSemaphoreFeatures;
    std::clog << std::format(
        "GPU{} {} {} EXPORTABLE={} IMPORTABLE={} compatible={:#x} exportFromImported={:#x}\n", g.index,
        timeline ? "timeline" : "binary", type == syncHandle ? "SYNC_FD" : "OPAQUE_FD", bool(f & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT),
        bool(f & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT), props.compatibleHandleTypes,
        props.exportFromImportedHandleTypes);
    return g.has(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME) && (props.compatibleHandleTypes & type) &&
           (f & (exporting ? VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT
                           : VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT));
}
bool syncSupport(const PhysicalGpuInfo& g, bool exporting) {
    return semaphore(g, syncHandle, exporting);
}

bool timelineSupport(const PhysicalGpuInfo& g) {
    return g.timeline && semaphore(g, timelineHandle, true, true);
}

void probe(VkInstance inst, const std::vector<PhysicalGpuInfo>& list, FrameSpec s) {
    unsigned n = 0;
    for (auto& group : DeviceGroup::enumerate(inst)) {
        std::cout << "group " << n++ << " subsetAllocation=" << group.subsetAllocation;
        for (auto phys : group.physicalDevices)
            for (auto& g : list)
                if (g.phys == phys)
                    std::cout << " GPU" << g.index;
        std::cout << '\n';
    }
    for (auto& g : list) {
        std::cout << std::format(
            "GPU{} timeline={} synchronization2={} dynamicRendering={} timestampPeriod={} ns\n", g.index,
            g.timeline, g.sync2, g.dynamicRendering, g.props.limits.timestampPeriod);
        for (auto name : {"VK_KHR_external_memory", "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
                          "VK_EXT_image_drm_format_modifier", "VK_KHR_external_semaphore",
                          "VK_KHR_external_semaphore_fd", "VK_KHR_timeline_semaphore", "VK_KHR_synchronization2",
                          "VK_EXT_physical_device_drm", "VK_EXT_pci_bus_info", "VK_EXT_queue_family_foreign",
                          "VK_EXT_memory_budget", "VK_KHR_swapchain", "VK_EXT_external_memory_host"}) {
            std::string_view ext = name;
            bool core = ((ext == "VK_KHR_external_memory" || ext == "VK_KHR_external_semaphore") &&
                         g.props.apiVersion >= VK_API_VERSION_1_1) ||
                        (ext == "VK_KHR_timeline_semaphore" && g.props.apiVersion >= VK_API_VERSION_1_2) ||
                        (ext == "VK_KHR_synchronization2" && g.props.apiVersion >= VK_API_VERSION_1_3);
            std::cout << std::format("  {} extension={} core={}\n", name, g.has(name), core);
        }
        for (unsigned i = 0; i < g.queues.size(); ++i)
            std::cout << std::format("  queue={} flags={:#x} timestampValidBits={}\n", i, g.queues[i].queueFlags,
                                     g.queues[i].timestampValidBits);
        for (unsigned i = 0; i < g.memProps.memoryTypeCount; ++i) {
            auto t = g.memProps.memoryTypes[i];
            std::cout << std::format("  type={} flags={:#x} heap={} heapBytes={}\n", i, t.propertyFlags,
                                     t.heapIndex, g.memProps.memoryHeaps[t.heapIndex].size);
        }
        std::cout.flush();
        semaphore(g, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT, true);
        syncSupport(g, true);
        timelineSupport(g);
        bufferSupport(g, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT);
        bufferSupport(g, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
        bufferSupport(g, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
        for (auto f : formats) {
            s.format = f;
            localSupport(g, s, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
            localSupport(g, s, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            auto mods = modifiers(g, f);
            std::clog << std::format("  {} {} modifiers\n", s.name(), mods.size());
            for (auto m : mods) {
                if (!g.dma())
                    std::clog << std::format("  {:#018x} planes={} features={:#x}, DMA_BUF unavailable\n", m.value,
                                             m.planes, m.features);
                imageSupport(g, s, m, VK_IMAGE_USAGE_TRANSFER_DST_BIT, true);
                imageSupport(g, s, m, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, false);
            }
        }
    }
    for (auto& b : list)
        for (auto& a : list)
            if (b.index != a.index)
                for (auto f : formats) {
                    s.format = f;
                    std::cout << std::format("GPU{} -> GPU{} {} common transfer modifiers:", b.index, a.index,
                                             s.name());
                    for (auto m : commonModifiers(modifiers(b, f), modifiers(a, f)))
                        std::cout << std::format(" {:#018x}", m.value);
                    std::cout << '\n';
                }
}
