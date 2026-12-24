#pragma once
#include "memory.h"
#include <memory>

struct IFrameTransport {
    std::string name, detail;
    virtual ~IFrameTransport() = default;
    virtual void send(VkCommandBuffer, unsigned, VkImage, bool reuse) = 0;
    virtual void receive(VkCommandBuffer, unsigned, VkImage) = 0;
    virtual bool hostCopy() const { return false; }
    virtual void bridge(unsigned) {}
};
std::unique_ptr<IFrameTransport> createTransport(const Device& b, const Device& a, FrameSpec, std::string_view name,
                                                 bool localOnly);
