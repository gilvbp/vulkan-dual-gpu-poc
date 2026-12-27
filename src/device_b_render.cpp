#include "device_b_render.h"

namespace {
constexpr uint32_t vertex[] =
#include "fullscreen.vert.inc"
    ;
constexpr uint32_t fragment[] =
#include "pattern.frag.inc"
    ;
struct Push {
    uint32_t id, w, h;
};
using Module = Owned<VkShaderModule, vkDestroyShaderModule>;
template <size_t N> Module shader(VkDevice dev, const uint32_t (&words)[N]) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof(words), words};
    Module m;
    vkCheck(vkCreateShaderModule(dev, &info, nullptr, m.put(dev)), "vkCreateShaderModule");
    return m;
}
} // namespace

void Renderer::init(const Device& d, FrameSpec s) {
    spec = s;
    VkDevice dev = d.vk;
    auto usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (!localSupport(d.gpu, s, usage))
        throw std::runtime_error("unsupported render target on B");
    for (auto& target : targets) {
        target.storage.makeImage(d, s, usage);
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = target.storage.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = s.format;
        view.subresourceRange = colorRange;
        vkCheck(vkCreateImageView(dev, &view, nullptr, target.view.put(dev)), "vkCreateImageView");
    }
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo l{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    l.pushConstantRangeCount = 1;
    l.pPushConstantRanges = &range;
    vkCheck(vkCreatePipelineLayout(dev, &l, nullptr, layout.put(dev)), "vkCreatePipelineLayout");
    auto vs = shader(dev, vertex), fs = shader(dev, fragment);
    VkPipelineShaderStageCreateInfo stages[]{
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs,
         "main"}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport{0, 0, float(s.width), float(s.height), 0, 1};
    VkRect2D scissor{{0, 0}, {s.width, s.height}};
    VkPipelineViewportStateCreateInfo vp{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, &viewport, 1, &scissor};
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState att{};
    att.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &att;
    VkPipelineRenderingCreateInfo render{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    render.colorAttachmentCount = 1;
    render.pColorAttachmentFormats = &spec.format;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &render};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &ms;
    info.pColorBlendState = &blend;
    info.layout = layout;
    vkCheck(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &info, nullptr, pipeline.put(dev)),
            "vkCreateGraphicsPipelines");
}

VkImage Renderer::draw(VkCommandBuffer cmd, unsigned i, uint32_t id) const {
    auto& target = targets[i];
    VkImage img = target.storage.image;
    constexpr auto output = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr auto write = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    constexpr auto layoutColor = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    imageBarrier(cmd, img, VK_IMAGE_LAYOUT_UNDEFINED, layoutColor, 0, 0, output, write);
    VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = target.view;
    att.imageLayout = layoutColor;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo render{VK_STRUCTURE_TYPE_RENDERING_INFO};
    render.renderArea.extent = {spec.width, spec.height};
    render.layerCount = 1;
    render.colorAttachmentCount = 1;
    render.pColorAttachments = &att;
    vkCmdBeginRendering(cmd, &render);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    Push push{id, spec.width, spec.height};
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    imageBarrier(cmd, img, layoutColor, srcLayout, output, write, transfer, readCopy);
    return img;
}
