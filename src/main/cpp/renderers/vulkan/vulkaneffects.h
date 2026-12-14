#ifndef LIBRETRODROID_VULKANEFFECTS_H
#define LIBRETRODROID_VULKANEFFECTS_H

#include <array>
#include <optional>
#include <vector>

#include <vulkan/vulkan.h>

#include "../../immersivemode.h"
#include "../../shadermanager.h"
#include "../../utils/rect.h"

#ifndef VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR
#define VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR 0x00000001
#endif

namespace libretrodroid {

/**
 * Draws core frames with the screen filters, HD mode, and dynamic background of the OpenGL renderer.
 *
 * HD mode needs extra passes at the size of the source, and the background a few tiny ones. They are
 * recorded by recordPasses() before the output's render pass begins. Everything runs on one queue and
 * each pass waits for the previous one, so a single set of images serves all frames in flight.
 */
class VulkanEffects {
public:
    struct Output {
        VkFormat format = VK_FORMAT_UNDEFINED;
        /** Null when the output uses dynamic rendering. */
        VkRenderPass renderPass = VK_NULL_HANDLE;
    };
    struct Texture {
        VkImageView view = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    };
    /** Vertex push constants: a column-major 2x2 matrix and an offset, in clip space. */
    struct QuadTransform {
        float matrix[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
        float offset[2] = { 0.0f, 0.0f };
    };

    bool initialize(VkDevice device, VkPipelineCache cache, Output output, uint32_t framesInFlight, bool pushDescriptors);

    // These destroy or replace objects, so the GPU must be idle.
    void deinitialize();
    void setShader(const ShaderManager::Config& config);
    void setBackground(const std::optional<ImmersiveMode::Config>& config);
    void resize(VkExtent2D sourceSize);

    bool needsResize(VkExtent2D sourceSize) const;

    void beginFrame(uint32_t frameIndex);
    void recordPasses(VkCommandBuffer cmd, Texture frame, bool updateBackground);

    // Inside the output's render pass.
    void drawBackground(VkCommandBuffer cmd, const QuadTransform& transform, Rect foreground, VkExtent2D extent);
    void drawFrame(VkCommandBuffer cmd, Texture frame, const QuadTransform& transform, VkRect2D scissor, VkExtent2D extent);

private:
    struct Target {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkExtent2D extent { 0, 0 };
    };
    struct SampledTexture {
        Texture texture;
        VkSampler sampler = VK_NULL_HANDLE;
    };
    struct FragmentParams {
        float first[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        float second[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    };
    struct Code {
        const uint32_t* words = nullptr;
        size_t size = 0;
    };

    bool createLayouts();
    bool createSamplers();
    bool createDescriptorSets(uint32_t framesInFlight);
    bool createPassRenderPass();
    VkPipeline createPipeline(Code fragment, bool toOutput, const VkSpecializationInfo* constants);

    bool createTarget(Target& target, VkExtent2D extent);
    void destroyTarget(Target& target);
    void destroyPipeline(VkPipeline& pipeline);
    void destroyBackground();

    void bindTextures(VkCommandBuffer cmd, const SampledTexture& source, const SampledTexture& previous);
    void draw(VkCommandBuffer cmd, VkPipeline pipeline, const QuadTransform& transform, const FragmentParams* params,
              VkRect2D scissor, VkExtent2D extent);
    void recordPass(VkCommandBuffer cmd, const Target& target, VkPipeline pipeline, const SampledTexture& source,
                    const SampledTexture& previous, const FragmentParams* params);

    VkDevice device = VK_NULL_HANDLE;
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    Output output {};

    VkDescriptorSetLayout descriptorSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkSampler linearSampler = VK_NULL_HANDLE;
    VkSampler nearestSampler = VK_NULL_HANDLE;
    VkSampler mirrorSampler = VK_NULL_HANDLE;
    /** For intermediate images: ready to be sampled as soon as it ends. */
    VkRenderPass passRenderPass = VK_NULL_HANDLE;

    PFN_vkVoidFunction pushDescriptorSet = nullptr;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> descriptorSets;
    uint32_t firstDescriptorSet = 0;
    uint32_t usedDescriptorSets = 0;

    VkPipeline framePipeline = VK_NULL_HANDLE;
    bool linearFrame = true;
    /** Passes of HD mode before the final one, each reading the one before it. */
    std::vector<VkPipeline> passPipelines;
    std::vector<Target> passTargets;

    std::optional<ImmersiveMode::Config> backgroundConfig;
    bool backgroundReady = false;
    bool backgroundCleared = false;
    uint32_t backgroundFrame = 0;
    uint32_t blendIndex = 0;
    std::array<float, 3> blurWeights { 0.0f, 0.0f, 0.0f };
    std::array<Target, 2> blendTargets {};
    Target blurTarget {};
    Target backgroundTarget {};
    VkPipeline blendPipeline = VK_NULL_HANDLE;
    VkPipeline blurPipeline = VK_NULL_HANDLE;
    VkPipeline backgroundPipeline = VK_NULL_HANDLE;
};

} // namespace libretrodroid

#endif // LIBRETRODROID_VULKANEFFECTS_H
