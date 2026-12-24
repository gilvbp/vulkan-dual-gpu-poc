#pragma once
#include "synchronization.h"
#include <cmath>
#include <memory>

struct IFrameTransport {
    std::string name, detail;
    virtual ~IFrameTransport() = default;
    virtual void send(VkCommandBuffer, unsigned, VkImage, bool reuse) = 0;
    virtual void receive(VkCommandBuffer, unsigned, VkImage) = 0;
    virtual bool hostCopy() const { return false; }
    virtual void bridge(unsigned) {}
    // Transports with their own cross-device copy. B signals rendered(n), A waits for delivered(n).
    virtual bool timeline() const { return false; }
    virtual SemaphoreOp rendered(uint64_t) const { return {}; }
    virtual SemaphoreOp delivered(uint64_t) const { return {}; }
    virtual void peerCopy(unsigned, uint64_t, bool /*cpuSync*/) {}
    virtual std::array<double, 2> peerTimes(unsigned) const { return {NAN, NAN}; }
    virtual void drain() noexcept {}
};
std::unique_ptr<IFrameTransport> createTransport(const Device& b, const Device& a, FrameSpec, std::string_view name,
                                                 bool localOnly);
