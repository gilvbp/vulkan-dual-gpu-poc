#include "device_group.h"
#include "util.h"
#include <stdexcept>

std::vector<DeviceGroupInfo> DeviceGroup::enumerate(VkInstance instance) {
    uint32_t count = 0;
    VkResult r = vkEnumeratePhysicalDeviceGroups(instance, &count, nullptr);
    vkCheck(r, "vkEnumeratePhysicalDeviceGroups count");

    std::vector<VkPhysicalDeviceGroupProperties> props(count);
    for (auto& p : props) {
        p.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
    }

    r = vkEnumeratePhysicalDeviceGroups(instance, &count, props.data());
    vkCheck(r, "vkEnumeratePhysicalDeviceGroups data");

    std::vector<DeviceGroupInfo> out;
    out.reserve(count);

    for (const auto& g : props) {
        DeviceGroupInfo info{};
        info.subsetAllocation = (g.subsetAllocation == VK_TRUE);
        info.physicalDevices.assign(g.physicalDevices, g.physicalDevices + g.physicalDeviceCount);
        out.push_back(std::move(info));
    }

    return out;
}
