#pragma once
#include "synchronization.h"
#include "vk_instance.h"

class Presentation {
    Owned<VkSwapchainKHR, vkDestroySwapchainKHR> chain;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    std::vector<Semaphore> finished;
    std::array<Semaphore, ringSize> acquired;
    const Device* d{};
    uint32_t index{};

  public:
    VkExtent2D size() const { return extent; }
    void init(const Device&, const Session&, FrameSpec);
    VkSemaphore acquire(unsigned);
    VkSemaphore blit(VkCommandBuffer, VkImage, FrameSpec) const;
    void present() const;
};
