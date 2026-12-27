#pragma once
#include <vulkan/vulkan.h>
#include <array>
#include <string>
#include <string_view>

inline constexpr std::array formats{VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                                    VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_R16G16B16A16_SFLOAT};
inline constexpr std::array formatNames{"bgra8", "rgba8", "rgb10a2", "rgba16f"};
inline constexpr std::array backends{"cuda-nvlink",   "dmabuf-native", "dmabuf-linear",
                                     "dmabuf-buffer", "gbm-dmabuf",    "host-visible"};
inline constexpr unsigned ringSize = 3;
struct FrameSpec {
    uint32_t width = 1920, height = 1080;
    VkFormat format = formats[0];
    VkExtent3D extent() const { return {width, height, 1}; }
    uint32_t pixelSize() const { return format == formats[3] ? 8 : 4; }
    VkDeviceSize bytes() const { return VkDeviceSize(width) * height * pixelSize(); }
    std::string_view name() const;
};
struct Options {
    FrameSpec spec;
    std::string render = "1", present = "0", backend = "auto", sync = "auto", output = "reports/benchmark";
    unsigned frames = 300;
    unsigned roundTrip = 0; // Generated frames returned per real frame.
    bool probe = false, all = false, benchmark = false, wsi = true, checksum = false, validation = false,
         help = false;
    bool sameGpu = false, localOnly = false;
};
Options parse(int argc, const char* const* argv);
void usage();
