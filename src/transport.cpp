#include "transport.h"
#include "cuda_transport.h"
#include <drm_fourcc.h>
#include <cstring>
#include <format>
#include <iostream>
#include <fcntl.h>
#ifdef POC_GBM
#include <gbm.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#endif

namespace {
constexpr auto writeBuffer = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr auto readBuffer = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
constexpr auto writeImage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr auto readImage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
struct Pair {
    Resource b, a;
};

class Transport : public IFrameTransport {
  protected:
    const Device &b, &a;
    FrameSpec spec;
    std::array<Pair, ringSize> slots;
    uint32_t other = VK_QUEUE_FAMILY_FOREIGN_EXT;
    std::string allocationInfo() const {
        return " B[" + slots.front().b.describe(b) + "] A[" + slots.front().a.describe(a) + "]";
    }
    Transport(const Device& b, const Device& a, FrameSpec s, std::string_view backend) : b(b), a(a), spec(s) {
        name = backend;
        if (b.gpu.uuid == a.gpu.uuid && b.gpu.driverUuid == a.gpu.driverUuid)
            other = VK_QUEUE_FAMILY_EXTERNAL;
        if (name != "host-visible" && other == VK_QUEUE_FAMILY_FOREIGN_EXT &&
            (!b.gpu.has(VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME) ||
             !a.gpu.has(VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)))
            throw std::runtime_error("cross-device ownership requires VK_EXT_queue_family_foreign");
    }
};
class HostVisibleTransport final : public Transport {
  public:
    HostVisibleTransport(const Device& b, const Device& a, FrameSpec s) : Transport(b, a, s, "host-visible") {
        detail = "two coherent mappings, CPU memcpy";
        for (auto& slot : slots) {
            slot.b.makeBuffer(b, s.bytes(), writeBuffer, true);
            slot.a.makeBuffer(a, s.bytes(), readBuffer, true);
        }
        detail += allocationInfo();
    }
    void send(VkCommandBuffer cmd, unsigned i, VkImage src, bool) override {
        download(cmd, src, slots[i].b.buffer, spec, true);
    }
    bool hostCopy() const override { return true; }
    void bridge(unsigned i) override { std::memcpy(slots[i].a.mapped, slots[i].b.mapped, spec.bytes()); }
    void receive(VkCommandBuffer cmd, unsigned i, VkImage dst) override {
        upload(cmd, slots[i].a.buffer, dst, spec);
    }
};
class DmaBufBufferTransport final : public Transport {
  public:
    DmaBufBufferTransport(const Device& b, const Device& a, FrameSpec s, VkMemoryPropertyFlags flags)
        : Transport(b, a, s, "dmabuf-buffer") {
        if (!bufferSupport(b.gpu, writeBuffer, true) || !bufferSupport(a.gpu, readBuffer, false))
            throw std::runtime_error("buffer DMA_BUF capability mismatch");
        detail = std::format("VkBuffer DMA_BUF B required={:#x}", flags);
        for (auto& slot : slots) {
            slot.b.exportFlags = flags;
            slot.b.makeBuffer(b, s.bytes(), writeBuffer, false, true);
            auto fd = slot.b.exportFd(b);
            slot.a.makeBuffer(a, s.bytes(), readBuffer, false, false, &fd, slot.b.allocation);
        }
        detail += allocationInfo();
    }
    void send(VkCommandBuffer cmd, unsigned i, VkImage src, bool reuse) override {
        VkBuffer buf = slots[i].b.buffer;
        if (reuse)
            bufferBarrier(cmd, buf, 0, 0, transfer, writeCopy, other, b.family);
        download(cmd, src, buf, spec, false);
        bufferBarrier(cmd, buf, transfer, writeCopy, 0, 0, b.family, other);
    }
    void receive(VkCommandBuffer cmd, unsigned i, VkImage dst) override {
        VkBuffer buf = slots[i].a.buffer;
        bufferBarrier(cmd, buf, 0, 0, transfer, readCopy, other, a.family);
        upload(cmd, buf, dst, spec);
        bufferBarrier(cmd, buf, transfer, readCopy, 0, 0, a.family, other);
    }
};

#ifdef POC_GBM
uint32_t fourcc(VkFormat fmt) {
    switch (fmt) {
    case VK_FORMAT_B8G8R8A8_UNORM:
        return DRM_FORMAT_ARGB8888;
    case VK_FORMAT_R8G8B8A8_UNORM:
        return DRM_FORMAT_ABGR8888;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        return DRM_FORMAT_ABGR2101010;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        return DRM_FORMAT_ABGR16161616F;
    default:
        throw std::runtime_error("missing DRM fourcc");
    }
}
void importGbm(Pair& slot, const Device& b, const Device& a, FrameSpec s, Layout& layout,
               const PhysicalGpuInfo& owner) {
    Fd node(open(owner.renderNode.c_str(), O_RDWR | O_CLOEXEC));
    struct stat st{};
    if (node.get() < 0 || fstat(node.get(), &st) < 0 || !S_ISCHR(st.st_mode) ||
        major(st.st_rdev) != owner.drmMajor || minor(st.st_rdev) != owner.drmMinor)
        throw std::runtime_error("cannot open matching render node " + owner.renderNode);
    std::unique_ptr<gbm_device, decltype(&gbm_device_destroy)> dev(gbm_create_device(node.get()),
                                                                   gbm_device_destroy);
    if (!dev)
        throw std::runtime_error("gbm_create_device failed: " + owner.renderNode);
    auto mod = layout.mod.value;
    std::unique_ptr<gbm_bo, decltype(&gbm_bo_destroy)> bo(
        gbm_bo_create_with_modifiers2(dev.get(), s.width, s.height, fourcc(s.format), &mod, 1, 0), gbm_bo_destroy);
    if (!bo)
        throw std::runtime_error(std::format("gbm_bo_create_with_modifiers2 {} fourcc={:#x} mod={:#x}: {}",
                                             owner.renderNode, fourcc(s.format), mod, std::strerror(errno)));
    if (gbm_bo_get_modifier(bo.get()) != mod || gbm_bo_get_plane_count(bo.get()) != int(layout.mod.planes))
        throw std::runtime_error("GBM changed modifier or number of planes");
    for (unsigned i = 0; i < layout.mod.planes; ++i) {
        if (gbm_bo_get_handle_for_plane(bo.get(), i).u32 != gbm_bo_get_handle_for_plane(bo.get(), 0).u32)
            throw std::runtime_error("disjoint GBM allocations unsupported");
        layout.planes[i].offset = gbm_bo_get_offset(bo.get(), i);
        layout.planes[i].rowPitch = gbm_bo_get_stride_for_plane(bo.get(), i);
    }
    Fd first(gbm_bo_get_fd(bo.get())), second(gbm_bo_get_fd(bo.get()));
    if (first.get() < 0 || second.get() < 0 || fstat(first.get(), &st) < 0 || st.st_size <= 0)
        throw std::runtime_error("GBM DMA_BUF fd/size unavailable");
    layout.size = st.st_size;
    slot.b.makeImage(b, s, writeImage, &layout, &first);
    slot.a.makeImage(a, s, readImage, &layout, &second);
    // Both Vulkan allocations now hold independent references to the payload.
}
#endif

class DmaBufImageTransport final : public Transport {
    bool externalAllocator;

  public:
    DmaBufImageTransport(const Device& b, const Device& a, FrameSpec s, std::string_view backend, Modifier m,
                         const PhysicalGpuInfo* gbmOwner, VkMemoryPropertyFlags flags)
        : Transport(b, a, s, backend), externalAllocator(gbmOwner != nullptr) {
        detail = std::format("DRM {:#018x} planes={} allocator={}", m.value, m.planes,
                             gbmOwner ? gbmOwner->renderNode : "Vulkan B");
        if (!gbmOwner)
            detail += std::format(" required={:#x}", flags);
        std::clog << detail << '\n';
        for (auto& slot : slots) {
            Layout layout{m};
            if (gbmOwner) {
#ifdef POC_GBM
                importGbm(slot, b, a, s, layout, *gbmOwner);
#else
                throw std::runtime_error("built without GBM");
#endif
            } else {
                slot.b.exportFlags = flags;
                slot.b.makeImage(b, s, writeImage, &layout);
                auto fd = slot.b.exportFd(b);
                slot.a.makeImage(a, s, readImage, &layout, &fd);
            }
        }
        detail += allocationInfo();
    }
    void send(VkCommandBuffer cmd, unsigned i, VkImage src, bool reuse) override {
        VkImage out = slots[i].b.image;
        bool acquire = reuse || externalAllocator;
        imageBarrier(cmd, out, reuse ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED, dstLayout, 0, 0,
                     transfer, writeCopy, acquire ? other : VK_QUEUE_FAMILY_IGNORED,
                     acquire ? b.family : VK_QUEUE_FAMILY_IGNORED);
        VkImageCopy copy{colorLayer, {}, colorLayer, {}, spec.extent()};
        vkCmdCopyImage(cmd, src, srcLayout, out, dstLayout, 1, &copy);
        imageBarrier(cmd, out, dstLayout, VK_IMAGE_LAYOUT_GENERAL, transfer, writeCopy, 0, 0, b.family, other);
    }
    void receive(VkCommandBuffer cmd, unsigned i, VkImage dst) override {
        VkImage in = slots[i].a.image;
        imageBarrier(cmd, in, VK_IMAGE_LAYOUT_GENERAL, srcLayout, 0, 0, transfer, readCopy, other, a.family);
        VkImageCopy copy{colorLayer, {}, colorLayer, {}, spec.extent()};
        vkCmdCopyImage(cmd, in, srcLayout, dst, dstLayout, 1, &copy);
        imageBarrier(cmd, in, srcLayout, VK_IMAGE_LAYOUT_GENERAL, transfer, readCopy, 0, 0, a.family, other);
    }
};
} // namespace

std::unique_ptr<IFrameTransport> createTransport(const Device& b, const Device& a, FrameSpec s,
                                                 std::string_view name, bool localOnly) {
    if (localOnly && (name == "host-visible" || name == "gbm-dmabuf"))
        throw std::runtime_error("requires a Vulkan device-local export");
    if (name == "host-visible")
        return std::make_unique<HostVisibleTransport>(b, a, s);
    if (name == "cuda-nvlink")
        return createCudaTransport(b, a, s);
    if (!b.gpu.dma() || !a.gpu.dma())
        throw std::runtime_error("missing DMA_BUF or external_memory_fd");
    constexpr VkMemoryPropertyFlags local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                    visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    // A non-local type can be GPU-only (no HOST_VISIBLE). Never map it.
    constexpr VkMemoryPropertyFlags choices[] = {local, local | visible, visible, 0};
    const unsigned placements = localOnly ? 2 : std::size(choices);
    if (name == "dmabuf-buffer") {
        std::string failures;
        for (unsigned i = 0; i < placements; ++i) {
            auto flags = choices[i];
            try {
                return std::make_unique<DmaBufBufferTransport>(b, a, s, flags);
            } catch (const std::runtime_error& e) {
                std::cerr << std::format("buffer flags={:#x}: {}\n", flags, e.what());
                failures += std::format(" flags={:#x} [{}]", flags, e.what());
            }
        }
        throw std::runtime_error(failures);
    }
    bool gbm = name == "gbm-dmabuf";
#ifndef POC_GBM
    if (gbm)
        throw std::runtime_error("built without GBM");
#endif
    if (!gbm && name != "dmabuf-native" && name != "dmabuf-linear")
        throw std::runtime_error("unknown backend");
    if (!b.gpu.modifiers() || !a.gpu.modifiers())
        throw std::runtime_error("missing image_drm_format_modifier");
    auto common = commonModifiers(modifiers(b.gpu, s.format), modifiers(a.gpu, s.format));
    std::string last = "no common modifier with compatible usage, extent and handle features";
    for (auto m : common) {
        if (!gbm && (name == "dmabuf-linear") != (m.value == DRM_FORMAT_MOD_LINEAR))
            continue;
        bool src = imageSupport(b.gpu, s, m, writeImage, !gbm);
        bool dst = imageSupport(a.gpu, s, m, readImage, false);
        if (!src || !dst)
            continue;
        std::string failures;
        for (unsigned attempt = 0; attempt < (gbm ? 2 : placements); ++attempt) {
            try {
                const auto* owner = gbm ? (attempt ? &a.gpu : &b.gpu) : nullptr;
                return std::make_unique<DmaBufImageTransport>(b, a, s, name, m, owner, choices[attempt]);
            } catch (const std::runtime_error& e) {
                auto reason = std::format("{} mod={:#x} attempt={}: {}", name, m.value, attempt, e.what());
                std::cerr << reason << '\n';
                failures += " [" + reason + "]";
            }
        }
        last = failures;
    }
    throw std::runtime_error(last);
}
