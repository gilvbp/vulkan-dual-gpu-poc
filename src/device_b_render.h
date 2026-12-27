#pragma once
#include "memory.h"
class Renderer {
    Owned<VkPipelineLayout, vkDestroyPipelineLayout> layout;
    Owned<VkPipeline, vkDestroyPipeline> pipeline;
    FrameSpec spec;
    struct Target {
        Resource storage;
        View view;
    };
    std::array<Target, ringSize> targets;

  public:
    void init(const Device&, FrameSpec);
    VkImage draw(VkCommandBuffer, unsigned, uint32_t) const;
};
