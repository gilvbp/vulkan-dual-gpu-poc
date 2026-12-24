#include "memory.h"
#include <drm_fourcc.h>
#include <format>
#include <iostream>
#include <limits>

uint32_t memoryType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t mask, VkMemoryPropertyFlags req,
                    VkMemoryPropertyFlags prefer) {
    for (auto need : {req | prefer, req})
        for (unsigned i = 0; i < mp.memoryTypeCount; ++i)
            if ((mask & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & need) == need))
                return i;
    throw std::runtime_error(
        std::format("no memory type: mask={:#x} required={:#x} preferred={:#x}", mask, req, prefer));
}

void Layout::check(FrameSpec s) const {
    if (!size || !mod.planes || mod.planes > planes.size())
        throw std::runtime_error("invalid DMA-BUF size or plane count");
    for (unsigned p = 0; p < mod.planes; ++p) {
        auto [offset, unused, pitch, array, depth] = planes[p];
        std::clog << std::format("  plane={} offset={} rowPitch={} bytes={}\n", p, offset, pitch, size);
        if (!pitch || offset >= size)
            throw std::runtime_error("invalid DMA-BUF offset/pitch");
        if (mod.value == DRM_FORMAT_MOD_LINEAR) {
            auto row = VkDeviceSize(s.width) * s.pixelSize();
            if (mod.planes != 1 || pitch < row || size - offset < row ||
                (s.height - 1) > (size - offset - row) / pitch)
                throw std::runtime_error("linear row pitch exceeds allocation or is too short");
        }
    }
}

void Resource::allocate(const Device& d, VkMemoryRequirements r, VkMemoryPropertyFlags required,
                        VkMemoryPropertyFlags preferred, bool exporting, Fd* fd, VkDeviceSize size) {
    device = d.vk;
    allocation = fd ? size : r.size;
    uint32_t bits = r.memoryTypeBits;
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, image,
                                            buffer};
    VkExportMemoryAllocateInfo exp{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, nullptr, handleType};
    VkImportMemoryFdInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, nullptr, dmaHandle};
    if (exporting || fd)
        std::clog << std::format(
            "  GPU{} {} {} req.size={} alignment={} memoryTypeBits={:#x} allocation={} dedicated=true\n",
            d.gpu.index, exporting ? "export" : "import", image ? "image" : "buffer", r.size, r.alignment, bits,
            allocation);
    if (exporting)
        dedicated.pNext = &exp;
    if (fd) {
        if (fd->get() < 0)
            throw std::runtime_error("invalid DMA-BUF fd");
        imp.fd = fd->get();
        dedicated.pNext = &imp;
        VkMemoryFdPropertiesKHR props{VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
        auto get = d.proc<PFN_vkGetMemoryFdPropertiesKHR>("vkGetMemoryFdPropertiesKHR");
        VkResult result = get(device, dmaHandle, imp.fd, &props);
        bits &= props.memoryTypeBits;
        std::clog << std::format(
            "  vkGetMemoryFdPropertiesKHR DMA_BUF fd={} VkResult={} fdBits={:#x} intersection={:#x}\n", imp.fd,
            int(result), props.memoryTypeBits, bits);
        vkCheck(result, "vkGetMemoryFdPropertiesKHR(DMA_BUF)");
        if (!bits)
            throw std::runtime_error(
                std::format("GPU{} DMA_BUF: memoryTypeBits intersection=0 (resource={:#x}, fd={:#x})", d.gpu.index,
                            r.memoryTypeBits, props.memoryTypeBits));
        if (allocation < r.size)
            throw std::runtime_error("DMA-BUF smaller than destination requirements");
    }
    if (exporting) {
        required = exportFlags;
        if (!(required & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            const auto& mp = d.gpu.memProps;
            for (unsigned i = 0; i < mp.memoryTypeCount; ++i)
                if (mp.memoryHeaps[mp.memoryTypes[i].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                    bits &= ~(1u << i);
        }
        preferred = 0;
    }
    auto type = typeIndex = memoryType(d.gpu.memProps, bits, required, preferred);
    if (fd || exporting)
        std::clog << std::format("  type={} flags={:#x}\n", type, d.gpu.memProps.memoryTypes[type].propertyFlags);
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated, allocation, type};
    vkCheck(vkAllocateMemory(device, &info, nullptr, memory.put(device)), "vkAllocateMemory");
    if (fd)
        fd->release(); // The implementation consumes the descriptor only on success.
    if (image)
        vkCheck(vkBindImageMemory(device, image, memory, 0), "vkBindImageMemory(offset=0)");
    else
        vkCheck(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory(offset=0)");
}

std::string Resource::describe(const Device& d) const {
    auto& mp = d.gpu.memProps;
    const auto& t = mp.memoryTypes[typeIndex];
    bool local = (mp.memoryHeaps[t.heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
    return std::format("type={} flags={:#x} heap={} {} bytes={}", typeIndex, t.propertyFlags, t.heapIndex,
                       local ? "device-local" : "non-local", allocation);
}

void Resource::makeBuffer(const Device& d, VkDeviceSize bytes, VkBufferUsageFlags usage, bool host, bool exporting,
                          Fd* imported, VkDeviceSize size, bool cached) {
    VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr, handleType};
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    if (exporting || imported)
        info.pNext = &ext;
    info.usage = usage;
    info.size = bytes;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    vkCheck(vkCreateBuffer(d.vk, &info, nullptr, buffer.put(d.vk)), "vkCreateBuffer");
    VkMemoryRequirements r{};
    vkGetBufferMemoryRequirements(d.vk, buffer, &r);
    auto coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    allocate(d, r, host ? coherent : 0,
             host ? (cached ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0) : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
             exporting, imported, size);
    if (host)
        vkCheck(vkMapMemory(device, memory, 0, bytes, 0, &mapped), "vkMapMemory");
}

void Resource::makeImage(const Device& d, FrameSpec s, VkImageUsageFlags usage, Layout* layout, Fd* imported) {
    VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr, dmaHandle};
    VkImageDrmFormatModifierListCreateInfoEXT list{
        VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT};
    VkImageDrmFormatModifierExplicitCreateInfoEXT explicitMod{
        VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT};
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = s.format;
    ci.extent = s.extent();
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (layout) {
        ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
        ci.pNext = &ext;
        if (imported) {
            layout->check(s);
            explicitMod.drmFormatModifier = layout->mod.value;
            explicitMod.drmFormatModifierPlaneCount = layout->mod.planes;
            explicitMod.pPlaneLayouts = layout->planes.data();
            ext.pNext = &explicitMod;
        } else {
            list.drmFormatModifierCount = 1;
            list.pDrmFormatModifiers = &layout->mod.value;
            ext.pNext = &list;
        }
    }
    vkCheck(vkCreateImage(d.vk, &ci, nullptr, image.put(d.vk)), "vkCreateImage");
    VkMemoryRequirements r{};
    vkGetImageMemoryRequirements(d.vk, image, &r);
    allocate(d, r, layout ? 0 : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
             layout && !imported, imported, layout ? layout->size : 0);
    if (!layout)
        return;
    VkImageDrmFormatModifierPropertiesEXT actual{VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT};
    auto get = d.proc<PFN_vkGetImageDrmFormatModifierPropertiesEXT>("vkGetImageDrmFormatModifierPropertiesEXT");
    vkCheck(get(d.vk, image, &actual), "vkGetImageDrmFormatModifierPropertiesEXT");
    if (actual.drmFormatModifier != layout->mod.value)
        throw std::runtime_error("driver changed modifier");
    layout->size = allocation;
    for (unsigned i = 0; i < layout->mod.planes; ++i) {
        VkImageSubresource sub{static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT << i), 0, 0};
        VkSubresourceLayout plane{};
        vkGetImageSubresourceLayout(d.vk, image, &sub, &plane);
        auto& expected = layout->planes.at(i);
        if (imported && (expected.rowPitch != plane.rowPitch || expected.offset != plane.offset))
            throw std::runtime_error(
                std::format("import changed plane {}: offset={} pitch={}", i, plane.offset, plane.rowPitch));
        // Explicit modifier creation requires zero size/arrayPitch/depthPitch for a single 2D layer.
        expected = {plane.offset, 0, plane.rowPitch, 0, 0};
    }
    layout->check(s);
}

void Resource::makeOpaqueImage(const Device& d, FrameSpec s, VkImageUsageFlags usage) {
    handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr, handleType};
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = s.format;
    ci.extent = s.extent();
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    vkCheck(vkCreateImage(d.vk, &ci, nullptr, image.put(d.vk)), "vkCreateImage OPAQUE_FD");
    VkMemoryRequirements r{};
    vkGetImageMemoryRequirements(d.vk, image, &r);
    allocate(d, r, 0, 0, true, nullptr, 0);
}

Fd Resource::exportFd(const Device& d) const {
    VkMemoryGetFdInfoKHR info{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, memory, handleType};
    int fd = -1;
    auto fn = d.proc<PFN_vkGetMemoryFdKHR>("vkGetMemoryFdKHR");
    vkCheck(fn(d.vk, &info, &fd), "vkGetMemoryFdKHR");
    return Fd(fd);
}
void download(VkCommandBuffer cmd, VkImage src, VkBuffer dst, FrameSpec s, bool host) {
    VkBufferImageCopy region{0, 0, 0, colorLayer, {}, s.extent()};
    vkCmdCopyImageToBuffer(cmd, src, srcLayout, dst, 1, &region);
    if (host)
        bufferBarrier(cmd, dst, transfer, writeCopy, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
}
void upload(VkCommandBuffer cmd, VkBuffer src, VkImage dst, FrameSpec s) {
    VkBufferImageCopy region{0, 0, 0, colorLayer, {}, s.extent()};
    vkCmdCopyBufferToImage(cmd, src, dst, dstLayout, 1, &region);
}
