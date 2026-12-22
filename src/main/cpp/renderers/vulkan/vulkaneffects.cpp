#include "vulkaneffects.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "../../log.h"
#include "../../vulkan/vulkancontext.h"
#include "../../vulkan/vulkaneffectshaders.h"
#include "../../vulkan/vulkanshaders.h"
// Declares the extension types that older NDK headers lack.
#include "vulkanrenderer.h"

namespace libretrodroid {

namespace {

constexpr VkFormat PASS_FORMAT = VK_FORMAT_R8G8B8A8_UNORM;
constexpr uint32_t FRAGMENT_PARAMS_OFFSET = 32;
// HD mode draws twice before the picture, the background four times, and the picture is drawn at most
// twice: on two outputs, or as two screen parts on one.
constexpr uint32_t DESCRIPTOR_SETS_PER_FRAME = 8;

/** Specialization constants shared by the HD mode shaders, at the IDs the shaders declare. */
struct UpscaleConstants {
    VkBool32 useDynamicBlend = VK_TRUE;
    float blendMinContrastEdge = 0.0f;
    float blendMaxContrastEdge = 0.5f;
    float blendMinSharpness = 0.0f;
    float blendMaxSharpness = 0.75f;
    float staticBlendSharpness = 0.0f;
    VkBool32 edgeUseFastLuma = VK_FALSE;
    float edgeMinValue = 0.03f;
    float edgeMinContrast = 2.0f;
    VkBool32 softEdgesSharpening = VK_TRUE;
    float softEdgesSharpeningAmount = 0.75f;
    float hardEdgesSearchMaxError = 0.25f;
    int32_t hardEdgesSearchMaxDistance = 4;
};

constexpr size_t UPSCALE_CONSTANT_COUNT = sizeof(UpscaleConstants) / 4;

UpscaleConstants readConstants(const ShaderManager::Config& config) {
    const auto params = ShaderManager::getParams(config);
    UpscaleConstants result;
    const auto number = [&](const char* name, float& value) {
        const auto found = params.find(name);
        if (found != params.end()) value = std::strtof(found->second.c_str(), nullptr);
    };
    const auto flag = [&](const char* name, VkBool32& value) {
        const auto found = params.find(name);
        if (found != params.end()) value = found->second == "1" ? VK_TRUE : VK_FALSE;
    };
    flag("USE_DYNAMIC_BLEND", result.useDynamicBlend);
    number("BLEND_MIN_CONTRAST_EDGE", result.blendMinContrastEdge);
    number("BLEND_MAX_CONTRAST_EDGE", result.blendMaxContrastEdge);
    number("BLEND_MIN_SHARPNESS", result.blendMinSharpness);
    number("BLEND_MAX_SHARPNESS", result.blendMaxSharpness);
    number("STATIC_BLEND_SHARPNESS", result.staticBlendSharpness);
    flag("EDGE_USE_FAST_LUMA", result.edgeUseFastLuma);
    number("EDGE_MIN_VALUE", result.edgeMinValue);
    number("EDGE_MIN_CONTRAST", result.edgeMinContrast);
    flag("SOFT_EDGES_SHARPENING", result.softEdgesSharpening);
    number("SOFT_EDGES_SHARPENING_AMOUNT", result.softEdgesSharpeningAmount);
    number("HARD_EDGES_SEARCH_MAX_ERROR", result.hardEdgesSearchMaxError);
    float distance = static_cast<float>(result.hardEdgesSearchMaxDistance);
    number("HARD_EDGES_SEARCH_MAX_DISTANCE", distance);
    result.hardEdgesSearchMaxDistance = std::max(1, static_cast<int32_t>(distance));
    return result;
}

VkShaderModule createModule(VkDevice device, const uint32_t* words, size_t size) {
    VkShaderModuleCreateInfo info {};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = size;
    info.pCode = words;
    VkShaderModule module = VK_NULL_HANDLE;
    const VkResult result = vkCreateShaderModule(device, &info, nullptr, &module);
    if (result != VK_SUCCESS) LOGE("vkCreateShaderModule failed: %d", result);
    return module;
}

} // namespace

#define SHADER_CODE(name) Code { shaders::name, sizeof(shaders::name) }

bool VulkanEffects::initialize(
    VkDevice vkDevice,
    VkPipelineCache cache,
    Output target,
    uint32_t framesInFlight,
    bool pushDescriptors
) {
    device = vkDevice;
    pipelineCache = cache;
    output = target;
    pushDescriptorSet = pushDescriptors ? vkGetDeviceProcAddr(device, "vkCmdPushDescriptorSetKHR") : nullptr;
    return createLayouts() && createSamplers() && createDescriptorSets(framesInFlight) && createPassRenderPass();
}

void VulkanEffects::deinitialize() {
    if (device == VK_NULL_HANDLE) return;
    destroyBackground();
    for (auto& target : passTargets) destroyTarget(target);
    for (auto& pipeline : passPipelines) destroyPipeline(pipeline);
    destroyPipeline(framePipeline);

    vkDestroyDescriptorPool(device, descriptorPool, nullptr);
    vkDestroyRenderPass(device, passRenderPass, nullptr);
    vkDestroySampler(device, linearSampler, nullptr);
    vkDestroySampler(device, nearestSampler, nullptr);
    vkDestroySampler(device, mirrorSampler, nullptr);
    vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
    vkDestroyDescriptorSetLayout(device, descriptorSetLayout, nullptr);
    *this = VulkanEffects {};
}

bool VulkanEffects::createLayouts() {
    std::array<VkDescriptorSetLayoutBinding, 2> bindings {};
    for (uint32_t i = 0; i < bindings.size(); ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo setInfo {};
    setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    setInfo.flags = pushDescriptorSet != nullptr ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0;
    setInfo.bindingCount = bindings.size();
    setInfo.pBindings = bindings.data();
    VkResult result = vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &descriptorSetLayout);
    if (result != VK_SUCCESS) {
        LOGE("vkCreateDescriptorSetLayout failed: %d", result);
        return false;
    }

    std::array<VkPushConstantRange, 2> ranges {};
    ranges[0] = { VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(QuadTransform) };
    ranges[1] = { VK_SHADER_STAGE_FRAGMENT_BIT, FRAGMENT_PARAMS_OFFSET, sizeof(FragmentParams) };
    VkPipelineLayoutCreateInfo layoutInfo {};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &descriptorSetLayout;
    layoutInfo.pushConstantRangeCount = ranges.size();
    layoutInfo.pPushConstantRanges = ranges.data();
    result = vkCreatePipelineLayout(device, &layoutInfo, nullptr, &pipelineLayout);
    if (result != VK_SUCCESS) LOGE("vkCreatePipelineLayout failed: %d", result);
    return result == VK_SUCCESS;
}

bool VulkanEffects::createSamplers() {
    const auto create = [&](VkFilter filter, VkSamplerAddressMode mode, VkSampler& sampler) {
        VkSamplerCreateInfo info {};
        info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        info.magFilter = filter;
        info.minFilter = filter;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        info.addressModeU = mode;
        info.addressModeV = mode;
        info.addressModeW = mode;
        const VkResult result = vkCreateSampler(device, &info, nullptr, &sampler);
        if (result != VK_SUCCESS) LOGE("vkCreateSampler failed: %d", result);
        return result == VK_SUCCESS;
    };
    return create(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, linearSampler) &&
           create(VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, nearestSampler) &&
           create(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, mirrorSampler);
}

bool VulkanEffects::createDescriptorSets(uint32_t framesInFlight) {
    if (pushDescriptorSet != nullptr) return true;
    const uint32_t count = framesInFlight * DESCRIPTOR_SETS_PER_FRAME;
    const VkDescriptorPoolSize size { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, count * 2 };
    VkDescriptorPoolCreateInfo poolInfo {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = count;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &size;
    VkResult result = vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptorPool);
    if (result == VK_SUCCESS) {
        const std::vector<VkDescriptorSetLayout> layouts(count, descriptorSetLayout);
        descriptorSets.resize(count);
        VkDescriptorSetAllocateInfo allocateInfo {};
        allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocateInfo.descriptorPool = descriptorPool;
        allocateInfo.descriptorSetCount = count;
        allocateInfo.pSetLayouts = layouts.data();
        result = vkAllocateDescriptorSets(device, &allocateInfo, descriptorSets.data());
    }
    if (result != VK_SUCCESS) LOGE("Unable to create descriptor sets: %d", result);
    return result == VK_SUCCESS;
}

bool VulkanEffects::createPassRenderPass() {
    VkAttachmentDescription attachment {};
    attachment.format = PASS_FORMAT;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    const VkAttachmentReference reference { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subpass {};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;

    // Earlier passes, including the previous frame's, finish reading before this one writes.
    std::array<VkSubpassDependency, 2> dependencies {};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo info {};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = dependencies.size();
    info.pDependencies = dependencies.data();
    const VkResult result = vkCreateRenderPass(device, &info, nullptr, &passRenderPass);
    if (result != VK_SUCCESS) LOGE("vkCreateRenderPass for effects failed: %d", result);
    return result == VK_SUCCESS;
}

VkPipeline VulkanEffects::createPipeline(Code fragment, bool toOutput, const VkSpecializationInfo* constants) {
    VkShaderModule vertexModule = createModule(device, quad_vert_spv, quad_vert_spv_size);
    VkShaderModule fragmentModule = createModule(device, fragment.words, fragment.size);
    VkPipeline pipeline = VK_NULL_HANDLE;

    if (vertexModule != VK_NULL_HANDLE && fragmentModule != VK_NULL_HANDLE) {
        std::array<VkPipelineShaderStageCreateInfo, 2> stages {};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertexModule;
        stages[0].pName = "main";
        stages[1] = stages[0];
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragmentModule;
        stages[1].pSpecializationInfo = constants;

        VkPipelineVertexInputStateCreateInfo vertexInput {};
        vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo inputAssembly {};
        inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport {};
        viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rasterization {};
        rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rasterization.polygonMode = VK_POLYGON_MODE_FILL;
        rasterization.cullMode = VK_CULL_MODE_NONE;
        rasterization.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample {};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blendAttachment {};
        blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend {};
        blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        blend.attachmentCount = 1;
        blend.pAttachments = &blendAttachment;
        const std::array<VkDynamicState, 2> dynamicStates { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynamic {};
        dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamic.dynamicStateCount = dynamicStates.size();
        dynamic.pDynamicStates = dynamicStates.data();

        VkGraphicsPipelineCreateInfo info {};
        info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        info.stageCount = stages.size();
        info.pStages = stages.data();
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &inputAssembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &rasterization;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = pipelineLayout;
        info.renderPass = toOutput ? output.renderPass : passRenderPass;

        VkPipelineRenderingCreateInfoKHR rendering {};
        rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &output.format;
        if (info.renderPass == VK_NULL_HANDLE) info.pNext = &rendering;

        const VkResult result = vkCreateGraphicsPipelines(device, pipelineCache, 1, &info, nullptr, &pipeline);
        if (result != VK_SUCCESS) {
            LOGE("vkCreateGraphicsPipelines failed: %d", result);
            VulkanContext::getInstance().logMemoryBudget();
            pipeline = VK_NULL_HANDLE;
        }
    }
    vkDestroyShaderModule(device, vertexModule, nullptr);
    vkDestroyShaderModule(device, fragmentModule, nullptr);
    return pipeline;
}

void VulkanEffects::setShader(const ShaderManager::Config& config) {
    destroyPipeline(framePipeline);
    for (auto& pipeline : passPipelines) destroyPipeline(pipeline);
    for (auto& target : passTargets) destroyTarget(target);
    passPipelines.clear();
    passTargets.clear();

    UpscaleConstants constants = readConstants(config);
    std::array<VkSpecializationMapEntry, UPSCALE_CONSTANT_COUNT> entries {};
    for (uint32_t i = 0; i < entries.size(); ++i) entries[i] = { i, i * 4, 4 };
    const VkSpecializationInfo info { static_cast<uint32_t>(entries.size()), entries.data(), sizeof(constants), &constants };

    Code frame = SHADER_CODE(quad_frag);
    std::vector<Code> passes;
    bool upscaler = false;
    switch (config.type) {
        case ShaderManager::Type::SHADER_DEFAULT:
            break;
        case ShaderManager::Type::SHADER_CRT:
            frame = SHADER_CODE(crt_frag);
            break;
        case ShaderManager::Type::SHADER_LCD:
            frame = SHADER_CODE(lcd_frag);
            break;
        case ShaderManager::Type::SHADER_SHARP:
            frame = SHADER_CODE(sharp_frag);
            break;
        case ShaderManager::Type::SHADER_UPSCALE_CUT:
            upscaler = true;
            frame = SHADER_CODE(cut_frag);
            break;
        case ShaderManager::Type::SHADER_UPSCALE_CUT2:
            upscaler = true;
            passes = { SHADER_CODE(cut2_flags_frag) };
            frame = SHADER_CODE(cut2_frag);
            break;
        case ShaderManager::Type::SHADER_UPSCALE_CUT3:
            upscaler = true;
            passes = { SHADER_CODE(cut3_patterns_frag), SHADER_CODE(cut3_flags_frag) };
            frame = SHADER_CODE(cut3_frag);
            break;
    }

    linearFrame = !upscaler;
    bool complete = true;
    for (const auto& pass : passes) {
        passPipelines.push_back(createPipeline(pass, false, &info));
        complete &= passPipelines.back() != VK_NULL_HANDLE;
    }
    if (complete) framePipeline = createPipeline(frame, true, upscaler ? &info : nullptr);
    if (framePipeline != VK_NULL_HANDLE) {
        passTargets.resize(passPipelines.size());
        return;
    }

    LOGE("Screen filter %d is unavailable; showing the picture without it", static_cast<int>(config.type));
    for (auto& pipeline : passPipelines) destroyPipeline(pipeline);
    passPipelines.clear();
    linearFrame = true;
    framePipeline = createPipeline(SHADER_CODE(quad_frag), true, nullptr);
}

void VulkanEffects::setBackground(const std::optional<ImmersiveMode::Config>& config) {
    destroyBackground();
    backgroundConfig = config;
    if (!config) return;

    // Two passes multiply, so each gets the square root of the brightness.
    const float sigma = 5.0f / 3.0f;
    const float near = std::exp(-1.0f / (2.0f * sigma * sigma));
    const float far = std::exp(-4.0f / (2.0f * sigma * sigma));
    const float scale = std::sqrt(config->blurBrightness) / (1.0f + 2.0f * near + 2.0f * far);
    blurWeights = { scale, near * scale, far * scale };

    const VkExtent2D extent {
        static_cast<uint32_t>(std::max(1, config->downscaledWidth)),
        static_cast<uint32_t>(std::max(1, config->downscaledHeight))
    };
    blendPipeline = createPipeline(SHADER_CODE(background_blend_frag), false, nullptr);
    blurPipeline = createPipeline(SHADER_CODE(background_blur_frag), false, nullptr);
    backgroundPipeline = createPipeline(SHADER_CODE(background_frag), true, nullptr);
    backgroundReady = blendPipeline != VK_NULL_HANDLE && blurPipeline != VK_NULL_HANDLE &&
                      backgroundPipeline != VK_NULL_HANDLE && createTarget(blendTargets[0], extent) &&
                      createTarget(blendTargets[1], extent) && createTarget(blurTarget, extent) &&
                      createTarget(backgroundTarget, extent);
    if (!backgroundReady) {
        LOGE("Dynamic background is unavailable");
        destroyBackground();
    }
}

void VulkanEffects::destroyBackground() {
    backgroundReady = false;
    backgroundCleared = false;
    backgroundFrame = 0;
    blendIndex = 0;
    destroyPipeline(blendPipeline);
    destroyPipeline(blurPipeline);
    destroyPipeline(backgroundPipeline);
    for (auto& target : blendTargets) destroyTarget(target);
    destroyTarget(blurTarget);
    destroyTarget(backgroundTarget);
}

bool VulkanEffects::needsResize(VkExtent2D sourceSize) const {
    return !passTargets.empty() &&
           (passTargets[0].extent.width != sourceSize.width || passTargets[0].extent.height != sourceSize.height);
}

void VulkanEffects::resize(VkExtent2D sourceSize) {
    bool created = true;
    for (auto& target : passTargets) {
        destroyTarget(target);
        created = created && createTarget(target, sourceSize);
    }
    if (created) return;
    LOGE("HD mode is unavailable at %ux%u", sourceSize.width, sourceSize.height);
    setShader({ ShaderManager::Type::SHADER_DEFAULT, {} });
}

bool VulkanEffects::createTarget(Target& target, VkExtent2D extent) {
    target.extent = extent;

    VkImageCreateInfo imageInfo {};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = PASS_FORMAT;
    imageInfo.extent = { extent.width, extent.height, 1 };
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device, &imageInfo, nullptr, &target.image) != VK_SUCCESS) return false;

    VkMemoryRequirements requirements {};
    vkGetImageMemoryRequirements(device, target.image, &requirements);
    VkPhysicalDeviceMemoryProperties memory {};
    vkGetPhysicalDeviceMemoryProperties(VulkanContext::getInstance().getGpu(), &memory);
    uint32_t type = 0;
    while (type < memory.memoryTypeCount &&
           ((requirements.memoryTypeBits & (1u << type)) == 0 ||
            (memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0)) {
        ++type;
    }
    if (type == memory.memoryTypeCount) return false;

    VkMemoryAllocateInfo allocateInfo {};
    allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = type;
    if (vkAllocateMemory(device, &allocateInfo, nullptr, &target.memory) != VK_SUCCESS) return false;
    if (vkBindImageMemory(device, target.image, target.memory, 0) != VK_SUCCESS) return false;

    VkImageViewCreateInfo viewInfo {};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = target.image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = PASS_FORMAT;
    viewInfo.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (vkCreateImageView(device, &viewInfo, nullptr, &target.view) != VK_SUCCESS) return false;

    VkFramebufferCreateInfo framebufferInfo {};
    framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebufferInfo.renderPass = passRenderPass;
    framebufferInfo.attachmentCount = 1;
    framebufferInfo.pAttachments = &target.view;
    framebufferInfo.width = extent.width;
    framebufferInfo.height = extent.height;
    framebufferInfo.layers = 1;
    return vkCreateFramebuffer(device, &framebufferInfo, nullptr, &target.framebuffer) == VK_SUCCESS;
}

void VulkanEffects::destroyTarget(Target& target) {
    vkDestroyFramebuffer(device, target.framebuffer, nullptr);
    vkDestroyImageView(device, target.view, nullptr);
    vkDestroyImage(device, target.image, nullptr);
    vkFreeMemory(device, target.memory, nullptr);
    target = {};
}

void VulkanEffects::destroyPipeline(VkPipeline& pipeline) {
    vkDestroyPipeline(device, pipeline, nullptr);
    pipeline = VK_NULL_HANDLE;
}

void VulkanEffects::beginFrame(uint32_t frameIndex) {
    firstDescriptorSet = frameIndex * DESCRIPTOR_SETS_PER_FRAME;
    usedDescriptorSets = 0;
}

void VulkanEffects::bindTextures(VkCommandBuffer cmd, const SampledTexture& source, const SampledTexture& previous) {
    const std::array<VkDescriptorImageInfo, 2> images { {
        { source.sampler, source.texture.view, source.texture.layout },
        { previous.sampler, previous.texture.view, previous.texture.layout },
    } };
    std::array<VkWriteDescriptorSet, 2> writes {};
    const uint32_t count = previous.texture.view != VK_NULL_HANDLE ? 2 : 1;
    for (uint32_t i = 0; i < count; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &images[i];
    }
    if (pushDescriptorSet != nullptr) {
        reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(pushDescriptorSet)(
            cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, count, writes.data()
        );
        return;
    }
    VkDescriptorSet set = descriptorSets[firstDescriptorSet + (usedDescriptorSets++ % DESCRIPTOR_SETS_PER_FRAME)];
    for (auto& write : writes) write.dstSet = set;
    vkUpdateDescriptorSets(device, count, writes.data(), 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &set, 0, nullptr);
}

void VulkanEffects::draw(
    VkCommandBuffer cmd,
    VkPipeline pipeline,
    const QuadTransform& transform,
    const FragmentParams* params,
    VkRect2D scissor,
    VkExtent2D extent
) {
    const VkViewport viewport {
        0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f
    };
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(transform), &transform);
    if (params != nullptr) {
        vkCmdPushConstants(
            cmd, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, FRAGMENT_PARAMS_OFFSET, sizeof(*params), params
        );
    }
    vkCmdDraw(cmd, 6, 1, 0, 0);
}

void VulkanEffects::recordPass(
    VkCommandBuffer cmd,
    const Target& target,
    VkPipeline pipeline,
    const SampledTexture& source,
    const SampledTexture& previous,
    const FragmentParams* params
) {
    const VkClearValue clear { { { 0.0f, 0.0f, 0.0f, 1.0f } } };
    VkRenderPassBeginInfo info {};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    info.renderPass = passRenderPass;
    info.framebuffer = target.framebuffer;
    info.renderArea.extent = target.extent;
    info.clearValueCount = 1;
    info.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    if (pipeline != VK_NULL_HANDLE) {
        bindTextures(cmd, source, previous);
        draw(cmd, pipeline, QuadTransform {}, params, { { 0, 0 }, target.extent }, target.extent);
    }
    vkCmdEndRenderPass(cmd);
}

void VulkanEffects::recordPasses(VkCommandBuffer cmd, Texture frame, bool updateBackground) {
    SampledTexture previous {};
    for (size_t i = 0; i < passPipelines.size(); ++i) {
        recordPass(cmd, passTargets[i], passPipelines[i], { frame, nearestSampler }, previous, nullptr);
        previous = { { passTargets[i].view }, nearestSampler };
    }

    if (!updateBackground || !backgroundReady) return;
    if (!backgroundCleared) {
        // The first blend reads a frame that was never drawn.
        backgroundCleared = true;
        recordPass(cmd, blendTargets[1 - blendIndex], VK_NULL_HANDLE, {}, {}, nullptr);
    } else if (++backgroundFrame % std::max(1, backgroundConfig->blurSkipUpdate) != 0) {
        return;
    }

    const Target& current = blendTargets[blendIndex];
    const Target& last = blendTargets[1 - blendIndex];
    blendIndex = 1 - blendIndex;

    FragmentParams blend;
    blend.first[0] = backgroundConfig->blendFactor;
    recordPass(cmd, current, blendPipeline, { frame, linearSampler }, { { last.view }, linearSampler }, &blend);

    FragmentParams blur;
    for (size_t i = 0; i < blurWeights.size(); ++i) blur.second[i] = blurWeights[i];
    blur.first[0] = 1.0f / static_cast<float>(current.extent.width);
    recordPass(cmd, blurTarget, blurPipeline, { { current.view }, linearSampler }, {}, &blur);
    blur.first[0] = 0.0f;
    blur.first[1] = 1.0f / static_cast<float>(current.extent.height);
    recordPass(cmd, backgroundTarget, blurPipeline, { { blurTarget.view }, linearSampler }, {}, &blur);
}

void VulkanEffects::drawBackground(
    VkCommandBuffer cmd,
    const QuadTransform& transform,
    Rect foreground,
    VkExtent2D extent
) {
    if (!backgroundReady || !backgroundCleared) return;
    if (foreground.getWidth() <= 0.0f || foreground.getHeight() <= 0.0f) return;
    FragmentParams params;
    params.first[0] = foreground.getX();
    params.first[1] = foreground.getY();
    params.first[2] = foreground.getX() + foreground.getWidth();
    params.first[3] = foreground.getY() + foreground.getHeight();
    bindTextures(cmd, { { backgroundTarget.view }, mirrorSampler }, {});
    draw(cmd, backgroundPipeline, transform, &params, { { 0, 0 }, extent }, extent);
}

void VulkanEffects::drawFrame(
    VkCommandBuffer cmd,
    Texture frame,
    const QuadTransform& transform,
    VkRect2D scissor,
    VkExtent2D extent
) {
    if (framePipeline == VK_NULL_HANDLE) return;
    SampledTexture previous {};
    if (!passTargets.empty()) previous = { { passTargets.back().view }, nearestSampler };
    bindTextures(cmd, { frame, linearFrame ? linearSampler : nearestSampler }, previous);
    draw(cmd, framePipeline, transform, nullptr, scissor, extent);
}

} // namespace libretrodroid
