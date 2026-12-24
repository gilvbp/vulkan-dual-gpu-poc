#include "device_a_present.h"
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <algorithm>
#include <iostream>
#include <bit>

static bool blitSupport(const Device& d, VkFormat format, VkFormatFeatureFlags mask) {
    VkFormatProperties2 props{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
    vkGetPhysicalDeviceFormatProperties2(d.gpu.phys, format, &props);
    return (props.formatProperties.optimalTilingFeatures & mask) == mask;
}
void Presentation::init(const Device& device, const Session& session, FrameSpec spec) {
    d = &device;
    auto surface = session.surface;
    auto phys = d->gpu.phys;
    VkSurfaceCapabilitiesKHR caps{};
    vkCheck(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &caps),
            "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !blitSupport(*d, spec.format, VK_FORMAT_FEATURE_BLIT_SRC_BIT))
        throw std::runtime_error("Wayland blit unsupported");
    uint32_t n = 0;
    vkCheck(vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, nullptr),
            "vkGetPhysicalDeviceSurfaceFormatsKHR count");
    std::vector<VkSurfaceFormatKHR> list(n);
    vkCheck(vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, list.data()),
            "vkGetPhysicalDeviceSurfaceFormatsKHR");
    VkSurfaceFormatKHR fmt{};
    for (auto f : list) {
        if (f.format == VK_FORMAT_UNDEFINED)
            f.format = VK_FORMAT_B8G8R8A8_UNORM;
        if (f.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ||
            !blitSupport(*d, f.format, VK_FORMAT_FEATURE_BLIT_DST_BIT))
            continue;
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) {
            fmt = f;
            break;
        }
        if (f.format == VK_FORMAT_B8G8R8A8_SRGB || f.format == VK_FORMAT_R8G8B8A8_SRGB)
            fmt = f;
    }
    if (!fmt.format)
        throw std::runtime_error("no suitable Wayland surface format");
    extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        int w, h;
        glfwGetFramebufferSize(session.window, &w, &h);
        extent.width = std::clamp(uint32_t(w), caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(uint32_t(h), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface;
    ci.minImageCount = std::max(caps.minImageCount, ringSize);
    if (caps.maxImageCount)
        ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = fmt.format;
    ci.imageColorSpace = fmt.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VkCompositeAlphaFlagBitsKHR(1u << std::countr_zero(caps.supportedCompositeAlpha));
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    ci.clipped = VK_TRUE;
    vkCheck(vkCreateSwapchainKHR(d->vk, &ci, nullptr, chain.put(d->vk)), "vkCreateSwapchainKHR FIFO");
    vkCheck(vkGetSwapchainImagesKHR(d->vk, chain, &n, nullptr), "vkGetSwapchainImagesKHR count");
    images.resize(n);
    vkCheck(vkGetSwapchainImagesKHR(d->vk, chain, &n, images.data()), "vkGetSwapchainImagesKHR");
    for (auto& sem : acquired)
        createSemaphore(*d, sem);
    finished.resize(n);
    for (auto& sem : finished)
        createSemaphore(*d, sem);
    std::clog << "Wayland FIFO " << extent.width << "x" << extent.height << " format=" << fmt.format
              << " images=" << n << "\n";
}
VkSemaphore Presentation::acquire(unsigned slot) {
    VkResult r = vkAcquireNextImageKHR(d->vk, chain, 5'000'000'000ull, acquired[slot], VK_NULL_HANDLE, &index);
    if (r != VK_SUBOPTIMAL_KHR)
        vkCheck(r, "vkAcquireNextImageKHR");
    return acquired[slot];
}
VkSemaphore Presentation::blit(VkCommandBuffer cmd, VkImage src, FrameSpec spec) const {
    auto dst = images[index];
    imageBarrier(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, dstLayout, 0, 0, transfer, writeCopy);
    VkImageBlit rect{};
    rect.srcSubresource = rect.dstSubresource = colorLayer;
    rect.srcOffsets[1] = {int(spec.width), int(spec.height), 1};
    rect.dstOffsets[1] = {int(extent.width), int(extent.height), 1};
    vkCmdBlitImage(cmd, src, srcLayout, dst, dstLayout, 1, &rect, VK_FILTER_NEAREST);
    imageBarrier(cmd, dst, dstLayout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, transfer, writeCopy, 0, 0);
    // Reuse only after reacquiring this particular swapchain image.
    return finished[index];
}
void Presentation::present() const {
    VkSwapchainKHR swap = chain;
    VkSemaphore sem = finished[index];
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &sem, 1, &swap, &index};
    VkResult r = vkQueuePresentKHR(d->queue, &pi);
    if (r != VK_SUBOPTIMAL_KHR)
        vkCheck(r, "vkQueuePresentKHR");
}
