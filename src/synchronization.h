#pragma once
#include "memory.h"
#include <span>

void createSemaphore(const Device&, Semaphore&, bool exportable = false);
struct SyncFd {
    Semaphore signal, wait;
    PFN_vkGetSemaphoreFdKHR getFd{};
    PFN_vkImportSemaphoreFdKHR importFd{};
    void init(const Device&, const Device&);
    void forward(const Device&, const Device&) const;
};
class Commands {
    Owned<VkCommandPool, vkDestroyCommandPool> pool;
    Owned<VkQueryPool, vkDestroyQueryPool> queries;
    Fence fence;
    const Device* d{};
    uint32_t validBits{};

  public:
    VkCommandBuffer cmd{};
    void init(const Device&);
    VkCommandBuffer begin();
    void stamp(unsigned) const;
    std::array<double, 2> times() const;
    void submit(std::span<const VkSemaphore> waits = {}, VkSemaphore done = {});
    VkResult wait() const;
};
double tickMs(uint64_t start, uint64_t end, unsigned bits, float period);
