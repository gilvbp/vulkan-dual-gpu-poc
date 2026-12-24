#include "benchmark.h"
#include "memory.h"
#include "synchronization.h"
#include <drm_fourcc.h>
#include <iostream>
#include <stdexcept>
#include <fcntl.h>

static void check(bool ok) {
    if (!ok)
        throw std::runtime_error("test condition failed");
}
template <typename F> void rejects(F f) {
    try {
        f();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("expected rejection");
}
int main() {
    auto stats = summarize({1., 4., 2., 3., NAN});
    check(stats.count == 4 && stats.mean == 2.5 && stats.median == 2.5 && std::abs(stats.p95 - 3.85) < 1e-10);
    check(summarize({}).count == 0);
    check(tickMs(0xfffffffe, 3, 32, 2) == 0.00001);
    check(std::isnan(tickMs(1, 2, 0, 1)));
    uint64_t nv = (uint64_t(DRM_FORMAT_MOD_VENDOR_NVIDIA) << 56) | 3;
    constexpr auto dst = VK_FORMAT_FEATURE_TRANSFER_DST_BIT, src = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    auto m = commonModifiers({{0, 1, dst}, {5, 2, dst}, {nv, 1, dst}, {6, 1, src}},
                             {{0, 1, src}, {5, 1, src}, {nv, 1, src}, {6, 1, src}});
    check(m.size() == 2 && m.front().value == nv && m.back().value == 0);
    VkPhysicalDeviceMemoryProperties mp{};
    mp.memoryTypeCount = 2;
    mp.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    check(memoryType(mp, 3, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 1);
    rejects([&] { memoryType(mp, 0, 0); });
    rejects([&] { memoryType(mp, 1, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT); });
    Layout layout{{0, 1, 0}, {{{0, 0, 256, 0, 0}}}, 512};
    layout.check({64, 2});
    rejects([&] { layout.check({65, 2}); });
    rejects([&] { layout.check({64, 3}); });
    int raw = open("/dev/null", O_RDONLY);
    {
        Fd f(raw);
        Fd g(std::move(f));
        check(f.get() == -1);
    }
    check(raw >= 0 && fcntl(raw, F_GETFD) == -1);
    PhysicalGpuInfo a{}, b{};
    a.pci = "0000:4b:00.0";
    b.pci = "0000:83:00.0";
    check(GpuSelect::resolve({a, b}, "1") == 1);
    check(GpuSelect::resolve({a, b}, "00000000:4B:00.0") == 0);
    rejects([&] { GpuSelect::resolve({a, b}, "4"); });
    const char* args[] = {"app", "--benchmark", "--width", "3840", "--format", "rgba16f"};
    auto o = parse(6, args);
    check(o.spec.bytes() == 3840 * 1080 * 8 && !o.wsi);
    const char* bad[] = {"app", "--benchmark", "--checksum"};
    rejects([&] { parse(3, bad); });
    const char* bad2[] = {"app", "--frames", "0"};
    rejects([&] { parse(3, bad2); });
    const char* cuda[] = {"app", "--backend", "cuda-nvlink", "--sync", "timeline", "--device-local-only"};
    check(parse(6, cuda).backend == "cuda-nvlink");
    check(nvlinkCarried(100, 100) && !nvlinkCarried(0, 100) && !nvlinkCarried(94, 100) && !nvlinkCarried(0, 0));
    const char* trip[] = {"app", "--round-trip", "2", "--process-gpu", "1", "--render-gpu", "0"};
    auto t = parse(7, trip);
    check(t.roundTrip == 2 && t.present == "1" && t.render == "0" && !t.wsi);
    const char* trip2[] = {"app", "--round-trip", "2", "--present"};
    rejects([&] { parse(4, trip2); });
    unsigned char frame[8] = {255};
    verifyFrame({2, 1}, 1, frame, frame);
    rejects([&] { verifyFrame({2, 1}, 2, frame, frame); });
    unsigned char corrupt[8] = {255, 0, 0, 0, 7};
    rejects([&] { verifyFrame({2, 1}, 1, frame, corrupt); });
    std::cout << "transport tests passed\n";
}
