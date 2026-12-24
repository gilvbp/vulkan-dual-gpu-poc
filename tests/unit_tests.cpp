#include "frame_mailbox.h"
#include "gpu_select.h"
#include "util.h"

#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& msg) : std::runtime_error(msg) {}
};

void require(bool condition, std::string_view message) {
    if (!condition) {
        throw TestFailure(std::string(message));
    }
}

PhysicalGpuInfo makeGpu(VkPhysicalDeviceType type) {
    PhysicalGpuInfo info{};
    info.props.deviceType = type;
    return info;
}

void testVkCheckAcceptsSuccess() {
    vkCheck(VK_SUCCESS, "success path");
}

void testVkCheckThrowsWithContext() {
    try {
        vkCheck(VK_ERROR_INITIALIZATION_FAILED, "init");
    } catch (const std::runtime_error& e) {
        const std::string message = e.what();
        require(message.find("init failed with VkResult=") != std::string::npos,
                "vkCheck error should include the caller context");
        require(message.find(std::to_string(VK_ERROR_INITIALIZATION_FAILED)) != std::string::npos,
                "vkCheck error should include the VkResult value");
        return;
    }

    throw TestFailure("vkCheck should throw for a non-success VkResult");
}

void testGpuSelectFindsFirstDiscreteGpu() {
    const std::vector<PhysicalGpuInfo> gpus = {
        makeGpu(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU),
        makeGpu(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU),
        makeGpu(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU),
    };

    require(GpuSelect::findDiscreteGpu(gpus) == 1,
            "findDiscreteGpu should return the first discrete GPU index");
}

void testGpuSelectSkipsRequestedIndex() {
    const std::vector<PhysicalGpuInfo> gpus = {
        makeGpu(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU),
        makeGpu(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU),
        makeGpu(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU),
    };

    require(GpuSelect::findDiscreteGpu(gpus, 0) == 2,
            "findDiscreteGpu should skip the requested GPU index");
}

void testGpuSelectReturnsMinusOneWhenNoMatch() {
    const std::vector<PhysicalGpuInfo> gpus = {
        makeGpu(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU),
        makeGpu(VK_PHYSICAL_DEVICE_TYPE_CPU),
    };

    require(GpuSelect::findDiscreteGpu(gpus) == -1,
            "findDiscreteGpu should return -1 when no discrete GPU exists");
    require(GpuSelect::findDiscreteGpu({}, -1) == -1,
            "findDiscreteGpu should return -1 for an empty GPU list");
}

void testFrameMailboxStartsEmpty() {
    FrameMailbox mailbox;
    uint64_t frameId = 42;
    uint32_t slot = 7;

    require(!mailbox.tryAcquireLatest(frameId, slot),
            "new FrameMailbox should not expose a frame");
    require(frameId == 42 && slot == 7,
            "failed acquire should not modify output arguments");
}

void testFrameMailboxPublishesAndConsumesLatestFrame() {
    FrameMailbox mailbox;
    uint64_t frameId = 0;
    uint32_t slot = 0;

    mailbox.publishRendered(10, 3);
    require(mailbox.tryAcquireLatest(frameId, slot),
            "published frame should be acquirable");
    require(frameId == 10 && slot == 3,
            "acquired frame should match the published frame and slot");

    mailbox.markConsumed(frameId);
    require(!mailbox.tryAcquireLatest(frameId, slot),
            "consumed frame should not be acquired again");
}

void testFrameMailboxKeepsOnlyNewestFrame() {
    FrameMailbox mailbox;
    uint64_t frameId = 0;
    uint32_t slot = 0;

    mailbox.publishRendered(11, 1);
    mailbox.publishRendered(12, 2);

    require(mailbox.tryAcquireLatest(frameId, slot),
            "latest published frame should be acquirable");
    require(frameId == 12 && slot == 2,
            "mailbox should expose the newest frame and slot");
}

struct TestCase {
    std::string_view name;
    void (*run)();
};

} // namespace

int main() {
    const std::vector<TestCase> tests = {
        {"vkCheck accepts success", testVkCheckAcceptsSuccess},
        {"vkCheck throws with context", testVkCheckThrowsWithContext},
        {"GpuSelect finds first discrete GPU", testGpuSelectFindsFirstDiscreteGpu},
        {"GpuSelect skips requested index", testGpuSelectSkipsRequestedIndex},
        {"GpuSelect returns -1 when no match", testGpuSelectReturnsMinusOneWhenNoMatch},
        {"FrameMailbox starts empty", testFrameMailboxStartsEmpty},
        {"FrameMailbox publishes and consumes latest frame", testFrameMailboxPublishesAndConsumesLatestFrame},
        {"FrameMailbox keeps only newest frame", testFrameMailboxKeepsOnlyNewestFrame},
    };

    int failures = 0;
    for (const TestCase& test : tests) {
        try {
            test.run();
            std::cout << "[PASS] " << test.name << '\n';
        } catch (const std::exception& e) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": " << e.what() << '\n';
        }
    }

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << tests.size() << " test(s) passed\n";
    return 0;
}
