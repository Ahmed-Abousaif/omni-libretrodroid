#include "vulkanrenderer.h"
#include <algorithm>
#include <cstring>
#include <chrono>
#include <fstream>
#include <cstdio>
#include <unistd.h>
#include <pthread.h>
#include "../../environment.h"
#include "../../stats.h"
#include "../../utils/adpf.h"

namespace libretrodroid {

VulkanRenderer::VulkanRenderer() = default;

VulkanRenderer::~VulkanRenderer() {
    deinitialize();
    std::lock_guard<std::mutex> lock(outputsMutex);
    if (pendingSecondaryWindow != nullptr) {
        ANativeWindow_release(pendingSecondaryWindow);
        pendingSecondaryWindow = nullptr;
    }
}

bool VulkanRenderer::initialize() {
    if (initialized) {
        return true;
    }

    VkDevice device = VulkanContext::getInstance().getDevice();
    VkSurfaceKHR surface = VulkanContext::getInstance().getSurface();
    if (device == VK_NULL_HANDLE || surface == VK_NULL_HANDLE) {
        LOGI("VulkanRenderer::initialize waiting for device (%p) and surface (%p)", device, (void*)(uintptr_t)surface);
        return false;
    }

    LOGI("Initializing VulkanRenderer on device %p...", device);

    dynamicRenderingSupported = VulkanContext::getInstance().isDynamicRenderingSupported();
    pushDescriptorSupported = VulkanContext::getInstance().isPushDescriptorSupported();
    synchronization2Supported = VulkanContext::getInstance().isSynchronization2Supported();

    pfnCmdBeginRendering = reinterpret_cast<PFN_vkCmdBeginRenderingKHR>(
        vkGetDeviceProcAddr(device, "vkCmdBeginRenderingKHR")
    );
    if (!pfnCmdBeginRendering) {
        pfnCmdBeginRendering = reinterpret_cast<PFN_vkCmdBeginRenderingKHR>(
            vkGetDeviceProcAddr(device, "vkCmdBeginRendering")
        );
    }
    pfnCmdEndRendering = reinterpret_cast<PFN_vkCmdEndRenderingKHR>(
        vkGetDeviceProcAddr(device, "vkCmdEndRenderingKHR")
    );
    if (!pfnCmdEndRendering) {
        pfnCmdEndRendering = reinterpret_cast<PFN_vkCmdEndRenderingKHR>(
            vkGetDeviceProcAddr(device, "vkCmdEndRendering")
        );
    }
    if (!pfnCmdBeginRendering || !pfnCmdEndRendering) {
        dynamicRenderingSupported = false;
    }

    pfnCmdPushDescriptorSetKHR = reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(
        vkGetDeviceProcAddr(device, "vkCmdPushDescriptorSetKHR")
    );
    if (!pfnCmdPushDescriptorSetKHR) {
        pushDescriptorSupported = false;
    }

    pfnQueueSubmit2 = reinterpret_cast<PFN_vkQueueSubmit2KHR>(
        vkGetDeviceProcAddr(device, "vkQueueSubmit2KHR")
    );
    if (!pfnQueueSubmit2) {
        pfnQueueSubmit2 = reinterpret_cast<PFN_vkQueueSubmit2KHR>(
            vkGetDeviceProcAddr(device, "vkQueueSubmit2")
        );
    }
    if (!pfnQueueSubmit2) {
        synchronization2Supported = false;
    }

    LOGI("VulkanRenderer pipeline features: dynamicRendering=%d, pushDescriptor=%d, synchronization2=%d",
         dynamicRenderingSupported, pushDescriptorSupported, synchronization2Supported);

    if (!createSwapchain()) {
        LOGE("Failed to create Vulkan swapchain");
        return false;
    }

    if (!dynamicRenderingSupported) {
        if (!createRenderPass()) {
            LOGE("Failed to create Vulkan render pass");
            return false;
        }

        // Now that render pass exists, create swapchain framebuffers
        destroySwapchain();
        if (!createSwapchain()) {
            LOGE("Failed to recreate Vulkan swapchain framebuffers");
            return false;
        }
    }

    initPipelineCache();

    if (!createPipeline()) {
        LOGE("Failed to create Vulkan graphics pipeline");
        return false;
    }

    if (!createDescriptorObjects()) {
        LOGE("Failed to create Vulkan descriptor objects");
        return false;
    }

    if (!createCommandBuffers()) {
        LOGE("Failed to create Vulkan command buffers");
        return false;
    }

    if (!createSyncObjects()) {
        LOGE("Failed to create Vulkan sync objects");
        return false;
    }

    initTimestampQueries();

    if (asyncPresentation) {
        startAsyncWorker();
    }

    initialized = true;
    LOGI("VulkanRenderer successfully initialized (asyncPresentation=%d)!", asyncPresentation);
    return true;
}

void VulkanRenderer::waitQueueIdleLocked() {
    VkQueue queue = VulkanContext::getInstance().getQueue();
    if (queue == VK_NULL_HANDLE) {
        return;
    }
    std::lock_guard<std::mutex> lock(VulkanContext::getInstance().getQueueMutex());
    vkQueueWaitIdle(queue);
}

void VulkanRenderer::setAllowMailbox(bool allow) {
    if (allowMailbox == allow) {
        return;
    }
    allowMailbox = allow;
    isDirtyFlag = true;
    if (initialized) {
        needsRecreate = true;
    }
}

void VulkanRenderer::setLinearFiltering(bool linear) {
    if (useLinearFiltering != linear) {
        useLinearFiltering = linear;
        isDirtyFlag = true;
        LOGI("VulkanRenderer filtering updated to %s", linear ? "LINEAR" : "NEAREST");
    }
}

void VulkanRenderer::setCacheDirectory(const std::string& dir) {
    cacheDirectory = dir;
}

std::string VulkanRenderer::getPipelineCacheFilePath() const {
    std::string baseDir = cacheDirectory;
    if (baseDir.empty()) {
        baseDir = Environment::getInstance().getSavesDirectory();
    }
    if (baseDir.empty()) {
        return "";
    }
    if (baseDir.back() != '/' && baseDir.back() != '\\') {
        baseDir += "/";
    }
    return baseDir + "vulkan_pipeline_cache.bin";
}

bool VulkanRenderer::initPipelineCache() {
    VkPhysicalDevice gpu = VulkanContext::getInstance().getGpu();
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (gpu == VK_NULL_HANDLE || device == VK_NULL_HANDLE) {
        return false;
    }

    if (pipelineCache != VK_NULL_HANDLE) {
        return true;
    }

    VkPhysicalDeviceProperties props {};
    vkGetPhysicalDeviceProperties(gpu, &props);

    std::vector<uint8_t> cacheData;
    std::string path = getPipelineCacheFilePath();

    if (!path.empty()) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (file.is_open()) {
            std::streamsize size = file.tellg();
            if (size >= static_cast<std::streamsize>(sizeof(VkPipelineCacheHeaderVersionOne))) {
                file.seekg(0, std::ios::beg);
                cacheData.resize(static_cast<size_t>(size));
                if (file.read(reinterpret_cast<char*>(cacheData.data()), size)) {
                    const auto* header = reinterpret_cast<const VkPipelineCacheHeaderVersionOne*>(cacheData.data());
                    bool valid = (header->headerSize >= sizeof(VkPipelineCacheHeaderVersionOne)) &&
                                 (header->headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE) &&
                                 (header->vendorID == props.vendorID) &&
                                 (header->deviceID == props.deviceID) &&
                                 (memcmp(header->pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE) == 0);
                    if (valid) {
                        LOGI("Loaded valid Vulkan pipeline cache from %s (%zu bytes)", path.c_str(), cacheData.size());
                    } else {
                        LOGW("Stale or invalid Vulkan pipeline cache in %s (vendor=0x%x vs 0x%x, device=0x%x vs 0x%x). Discarding.",
                             path.c_str(), header->vendorID, props.vendorID, header->deviceID, props.deviceID);
                        cacheData.clear();
                        file.close();
                        std::remove(path.c_str());
                    }
                } else {
                    cacheData.clear();
                }
            } else {
                LOGW("Vulkan pipeline cache file %s too small (%zu bytes). Discarding.", path.c_str(), static_cast<size_t>(size));
                cacheData.clear();
                file.close();
                std::remove(path.c_str());
            }
        }
    }

    VkPipelineCacheCreateInfo pci {};
    pci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    if (!cacheData.empty()) {
        pci.initialDataSize = cacheData.size();
        pci.pInitialData = cacheData.data();
    }

    VkResult res = vkCreatePipelineCache(device, &pci, nullptr, &pipelineCache);
    if (res != VK_SUCCESS) {
        LOGW("vkCreatePipelineCache with initial data failed: %d. Retrying with empty cache.", res);
        pci.initialDataSize = 0;
        pci.pInitialData = nullptr;
        res = vkCreatePipelineCache(device, &pci, nullptr, &pipelineCache);
        if (res != VK_SUCCESS) {
            LOGE("vkCreatePipelineCache failed: %d", res);
            pipelineCache = VK_NULL_HANDLE;
            return false;
        }
    }

    return true;
}

void VulkanRenderer::savePipelineCache() {
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (device == VK_NULL_HANDLE || pipelineCache == VK_NULL_HANDLE || !pipelineCacheDirty) {
        return;
    }

    size_t dataSize = 0;
    VkResult res = vkGetPipelineCacheData(device, pipelineCache, &dataSize, nullptr);
    if (res != VK_SUCCESS || dataSize <= sizeof(VkPipelineCacheHeaderVersionOne)) {
        return;
    }

    std::vector<uint8_t> data(dataSize);
    res = vkGetPipelineCacheData(device, pipelineCache, &dataSize, data.data());
    if (res != VK_SUCCESS) {
        LOGE("vkGetPipelineCacheData failed: %d", res);
        return;
    }

    std::string path = getPipelineCacheFilePath();
    if (path.empty()) {
        return;
    }

    std::string tmpPath = path + ".tmp";
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        LOGW("Failed to open temporary pipeline cache file %s for writing", tmpPath.c_str());
        return;
    }

    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(dataSize));
    out.close();

    if (std::rename(tmpPath.c_str(), path.c_str()) != 0) {
        LOGW("Failed to rename temporary pipeline cache to %s", path.c_str());
    } else {
        LOGI("Persisted Vulkan pipeline cache to %s (%.2f KB)", path.c_str(), dataSize / 1024.0f);
        pipelineCacheDirty = false;
    }
}

void VulkanRenderer::onTrimMemory(int level) {
    LOGI("VulkanRenderer::onTrimMemory(level=%d)", level);

    flushAsync();

    // Save pipeline cache on memory pressure or when UI is hidden
    savePipelineCache();

    if (level >= 80 /* TRIM_MEMORY_COMPLETE */) {
        waitQueueIdleLocked();
    }

    // Log active memory budget & heap usage
    VulkanContext::getInstance().logMemoryBudget();
}

void VulkanRenderer::destroyPipelineCache() {
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (device != VK_NULL_HANDLE && pipelineCache != VK_NULL_HANDLE) {
        vkDestroyPipelineCache(device, pipelineCache, nullptr);
        pipelineCache = VK_NULL_HANDLE;
    }
    pipelineCacheDirty = false;
}

void VulkanRenderer::destroyRenderFinishedSemaphores() {
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (device == VK_NULL_HANDLE) {
        renderFinishedSemaphores.clear();
        return;
    }
    for (VkSemaphore semaphore : renderFinishedSemaphores) {
        if (semaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device, semaphore, nullptr);
        }
    }
    renderFinishedSemaphores.clear();
}

void VulkanRenderer::ensureRenderFinishedSemaphores(uint32_t count) {
    if (renderFinishedSemaphores.size() == count) {
        return;
    }
    destroyRenderFinishedSemaphores();
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (device == VK_NULL_HANDLE || count == 0) {
        return;
    }
    renderFinishedSemaphores.assign(count, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo sci {};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (uint32_t i = 0; i < count; ++i) {
        if (vkCreateSemaphore(device, &sci, nullptr, &renderFinishedSemaphores[i]) != VK_SUCCESS) {
            LOGE("vkCreateSemaphore failed for swapchain image %u", i);
            renderFinishedSemaphores[i] = VK_NULL_HANDLE;
        }
    }
}

void VulkanRenderer::deinitialize() {
    LOGI("Deinitializing VulkanRenderer...");
    stopAsyncWorker();
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (device != VK_NULL_HANDLE) {
        waitQueueIdleLocked();

        destroySecondaryOutput();

        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
            if (imageAvailableSemaphores[i] != VK_NULL_HANDLE) {
                vkDestroySemaphore(device, imageAvailableSemaphores[i], nullptr);
                imageAvailableSemaphores[i] = VK_NULL_HANDLE;
            }
        }
        destroyRenderFinishedSemaphores();

        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
            if (commandPools[i] != VK_NULL_HANDLE) {
                vkDestroyCommandPool(device, commandPools[i], nullptr);
                commandPools[i] = VK_NULL_HANDLE;
                commandBuffers[i] = VK_NULL_HANDLE;
            }
        }

        if (samplerLinear != VK_NULL_HANDLE) {
            vkDestroySampler(device, samplerLinear, nullptr);
            samplerLinear = VK_NULL_HANDLE;
        }

        if (samplerNearest != VK_NULL_HANDLE) {
            vkDestroySampler(device, samplerNearest, nullptr);
            samplerNearest = VK_NULL_HANDLE;
        }


        if (descriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(device, descriptorPool, nullptr);
            descriptorPool = VK_NULL_HANDLE;
        }

        savePipelineCache();
        destroyPipelineCache();

        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }

        if (pipelineLayout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
            pipelineLayout = VK_NULL_HANDLE;
        }

        if (descriptorSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(device, descriptorSetLayout, nullptr);
            descriptorSetLayout = VK_NULL_HANDLE;
        }

        if (renderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, renderPass, nullptr);
            renderPass = VK_NULL_HANDLE;
        }

        cleanupTimestampQueries();

        destroySwapchain();
    }

    initialized = false;
}

bool VulkanRenderer::surfaceMismatch() const {
    VkPhysicalDevice gpu = VulkanContext::getInstance().getGpu();
    VkSurfaceKHR surface = VulkanContext::getInstance().getSurface();
    if (gpu == VK_NULL_HANDLE || surface == VK_NULL_HANDLE || swapchain == VK_NULL_HANDLE) {
        return false;
    }
    VkSurfaceCapabilitiesKHR caps {};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps) != VK_SUCCESS) {
        return false;
    }
    if (caps.currentTransform != currentTransform) {
        return true;
    }
    if (caps.currentExtent.width != 0xFFFFFFFF &&
        (caps.currentExtent.width != swapchainExtent.width ||
         caps.currentExtent.height != swapchainExtent.height)) {
        return true;
    }
    return false;
}

void VulkanRenderer::updateScreenSize(uint32_t width, uint32_t height) {
    LOGI("VulkanRenderer::updateScreenSize %u x %u", width, height);
    const bool sizeChanged = screenWidth != width || screenHeight != height;
    if (sizeChanged) {
        screenWidth = width;
        screenHeight = height;
        pushConstantsDirty = true;
        isDirtyFlag = true;
    }
    if (initialized && (sizeChanged || surfaceMismatch())) {
        flushAsync();
        waitQueueIdleLocked();
        destroySwapchain();
        createSwapchain();
    }
}

void VulkanRenderer::updateAspectRatio(float aspectRatio) {
    if (aspectRatio > 0.0f && currentAspectRatio != aspectRatio) {
        currentAspectRatio = aspectRatio;
        pushConstantsDirty = true;
        isDirtyFlag = true;
    }
}

void VulkanRenderer::updateViewport(Rect viewport, bool stretch) {
    currentViewport = viewport;
    stretchViewport = stretch;
    pushConstantsDirty = true;
    isDirtyFlag = true;
}

void VulkanRenderer::updateViewportAlignment(unsigned int alignment) {
    if (viewportAlignment != alignment) {
        viewportAlignment = alignment;
        pushConstantsDirty = true;
        isDirtyFlag = true;
    }
}

Rect VulkanRenderer::getContentBounds() const {
    float displayW = static_cast<float>(screenWidth > 0 ? screenWidth : (swapchainExtent.width > 0 ? swapchainExtent.width : 1));
    float displayH = static_cast<float>(screenHeight > 0 ? screenHeight : (swapchainExtent.height > 0 ? swapchainExtent.height : 1));
    if (screenWidth == 0 || screenHeight == 0) {
        if (currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) {
            displayW = static_cast<float>(swapchainExtent.height > 0 ? swapchainExtent.height : 1);
            displayH = static_cast<float>(swapchainExtent.width > 0 ? swapchainExtent.width : 1);
        }
    }
    float targetAspect = currentAspectRatio > 0.0f ? currentAspectRatio : (4.0f / 3.0f);
    targetAspect *= sourceCrop.getWidth() / sourceCrop.getHeight();
    return fitContent(displayW, displayH, targetAspect, currentViewport, stretchViewport, viewportAlignment);
}

Rect VulkanRenderer::fitContent(
    float displayW,
    float displayH,
    float targetAspect,
    Rect viewport,
    bool stretch,
    unsigned int alignment
) {
    if (stretch) {
        return viewport;
    }

    float vpW = displayW * viewport.getWidth();
    float vpH = displayH * viewport.getHeight();
    float vpAspect = vpW / (vpH > 0.0f ? vpH : 1.0f);

    float scaleX = viewport.getWidth();
    float scaleY = viewport.getHeight();

    if (targetAspect > vpAspect) {
        scaleY *= (vpAspect / targetAspect);
    } else {
        scaleX *= (targetAspect / vpAspect);
    }

    float logicalOffsetX = (viewport.getX() * 2.0f) - (1.0f - viewport.getWidth());
    float logicalOffsetY = (viewport.getY() * 2.0f) - (1.0f - viewport.getHeight());

    float emptyVerticalSpace = viewport.getHeight() - scaleY;
    if (alignment == 1 /* V_ALIGN_TOP */) {
        logicalOffsetY -= emptyVerticalSpace;
    } else if (alignment == 2 /* V_ALIGN_BOTTOM */) {
        logicalOffsetY += emptyVerticalSpace;
    }

    return Rect((logicalOffsetX - scaleX + 1.0f) * 0.5f,
                (logicalOffsetY - scaleY + 1.0f) * 0.5f, scaleX, scaleY);
}

std::pair<float, float> VulkanRenderer::getRelativePosition(float touchX, float touchY) {
    auto bounds = getContentBounds();
    float x = (touchX + 1.0f) * 0.5f - bounds.getX();
    float y = (touchY + 1.0f) * 0.5f - bounds.getY();
    if (bounds.getWidth() <= 0 || bounds.getHeight() <= 0 ||
        x < 0 || y < 0 || x > bounds.getWidth() || y > bounds.getHeight()) {
        return {-10.0f, -10.0f};
    }
    return {
        sourceCrop.getX() + sourceCrop.getWidth() * x / bounds.getWidth(),
        sourceCrop.getY() + sourceCrop.getHeight() * y / bounds.getHeight()
    };
}

void VulkanRenderer::updateSourceCrop(Rect crop) {
    if (crop.getWidth() <= 0.0f || crop.getHeight() <= 0.0f) {
        crop = Rect(0.0f, 0.0f, 1.0f, 1.0f);
    }
    sourceCrop = crop;
    pushConstantsDirty = true;
    isDirtyFlag = true;
}

void VulkanRenderer::updateSecondaryOutput(ANativeWindow* window, Rect crop) {
    if (window != nullptr) {
        ANativeWindow_acquire(window);
    }
    std::lock_guard<std::mutex> lock(outputsMutex);
    if (pendingSecondary && pendingSecondaryWindow != nullptr) {
        ANativeWindow_release(pendingSecondaryWindow);
    }
    pendingSecondary = true;
    pendingSecondaryWindow = window;
    pendingSecondaryCrop = crop;
    isDirtyFlag = true;
}

bool VulkanRenderer::createSwapchain() {
    VkPhysicalDevice gpu = VulkanContext::getInstance().getGpu();
    VkDevice device = VulkanContext::getInstance().getDevice();
    VkSurfaceKHR surface = VulkanContext::getInstance().getSurface();
    if (gpu == VK_NULL_HANDLE || device == VK_NULL_HANDLE || surface == VK_NULL_HANDLE) {
        return false;
    }

    VkSurfaceCapabilitiesKHR caps;
    VkResult res = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps);
    if (res != VK_SUCCESS) {
        LOGE("vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed: %d", res);
        return false;
    }

    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &formatCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &formatCount, formats.data());

    swapchainFormat = VK_FORMAT_R8G8B8A8_UNORM;
    VkColorSpaceKHR colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    bool foundFormat = false;
    for (const auto& f : formats) {
        if ((f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            swapchainFormat = f.format;
            colorSpace = f.colorSpace;
            foundFormat = true;
            break;
        }
    }
    if (!foundFormat && !formats.empty()) {
        swapchainFormat = formats[0].format;
        colorSpace = formats[0].colorSpace;
    }

    currentTransform = caps.currentTransform;

    if (caps.currentExtent.width != 0xFFFFFFFF && caps.currentExtent.width > 0) {
        swapchainExtent = caps.currentExtent;
        // currentExtent is the window in its current orientation. Aspect and
        // pixel fit have to use this, not a size cached from the previous rotation.
        screenWidth = swapchainExtent.width;
        screenHeight = swapchainExtent.height;
    } else {
        uint32_t w = screenWidth > 0 ? screenWidth : 1920;
        uint32_t h = screenHeight > 0 ? screenHeight : 1080;
        if (currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) {
            std::swap(w, h);
        }
        swapchainExtent.width = std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width);
        swapchainExtent.height = std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height);
    }

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount) {
        imageCount = caps.maxImageCount;
    }

    LOGI("Creating swapchain: extent %u x %u, transform: %d, images: %u, format: %d",
         swapchainExtent.width, swapchainExtent.height, (int)currentTransform, imageCount, swapchainFormat);

    VkSwapchainCreateInfoKHR sci {};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = surface;
    sci.minImageCount = imageCount;
    sci.imageFormat = swapchainFormat;
    sci.imageColorSpace = colorSpace;
    sci.imageExtent = swapchainExtent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = currentTransform;
    uint32_t presentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &presentModeCount, nullptr);
    std::vector<VkPresentModeKHR> presentModes(presentModeCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &presentModeCount, presentModes.data());

    for (auto pm : presentModes) {
        LOGI("Supported swapchain present mode: %d (%s)", pm,
             pm == VK_PRESENT_MODE_IMMEDIATE_KHR ? "IMMEDIATE" :
             pm == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX" :
             pm == VK_PRESENT_MODE_FIFO_KHR ? "FIFO" :
             pm == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? "FIFO_RELAXED" : "OTHER");
    }

    bool hasMailbox = false;
    bool hasFifoRelaxed = false;
    bool hasImmediate = false;
    for (auto pm : presentModes) {
        if (pm == VK_PRESENT_MODE_MAILBOX_KHR) hasMailbox = true;
        if (pm == VK_PRESENT_MODE_FIFO_RELAXED_KHR) hasFifoRelaxed = true;
        if (pm == VK_PRESENT_MODE_IMMEDIATE_KHR) hasImmediate = true;
    }

    VkPresentModeKHR chosenPresentMode = VK_PRESENT_MODE_FIFO_KHR;
    if (allowMailbox) {
        if (hasMailbox) {
            chosenPresentMode = VK_PRESENT_MODE_MAILBOX_KHR;
        } else if (hasFifoRelaxed) {
            chosenPresentMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        } else if (hasImmediate) {
            chosenPresentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        }
    } else {
        // Under standard pacing, FIFO_RELAXED prevents momentary frame-time variance
        // from halving perceived framerate from 60 FPS down to 30 FPS.
        if (hasFifoRelaxed) {
            chosenPresentMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        }
    }

    usingMailbox = (chosenPresentMode == VK_PRESENT_MODE_MAILBOX_KHR);
    LOGI("Selected swapchain present mode: %d (%s, allowMailbox=%d)",
         chosenPresentMode,
         chosenPresentMode == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX" :
         chosenPresentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? "FIFO_RELAXED" :
         chosenPresentMode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "IMMEDIATE" : "FIFO",
         allowMailbox);

    sci.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)) {
        sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    }

    sci.presentMode = chosenPresentMode;
    sci.clipped = VK_TRUE;

    res = vkCreateSwapchainKHR(device, &sci, nullptr, &swapchain);
    if (res != VK_SUCCESS) {
        LOGE("vkCreateSwapchainKHR failed: %d", res);
        if (res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY) {
            LOGE("CRITICAL: Out of memory creating swapchain");
            VulkanContext::getInstance().logMemoryBudget();
        }
        return false;
    }

    uint32_t actualImageCount = 0;
    vkGetSwapchainImagesKHR(device, swapchain, &actualImageCount, nullptr);
    swapchainImages.resize(actualImageCount);
    vkGetSwapchainImagesKHR(device, swapchain, &actualImageCount, swapchainImages.data());

    swapchainImageViews.resize(actualImageCount);
    for (size_t i = 0; i < actualImageCount; ++i) {
        VkImageViewCreateInfo ivci {};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = swapchainImages[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = swapchainFormat;
        ivci.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
        ivci.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
        ivci.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
        ivci.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.baseMipLevel = 0;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.baseArrayLayer = 0;
        ivci.subresourceRange.layerCount = 1;

        res = vkCreateImageView(device, &ivci, nullptr, &swapchainImageViews[i]);
        if (res != VK_SUCCESS) {
            LOGE("vkCreateImageView failed for swapchain image %zu: %d", i, res);
            return false;
        }
    }

    if (!dynamicRenderingSupported && renderPass != VK_NULL_HANDLE) {
        swapchainFramebuffers.resize(actualImageCount);
        for (size_t i = 0; i < actualImageCount; ++i) {
            VkImageView attachments[] = { swapchainImageViews[i] };
            VkFramebufferCreateInfo fci {};
            fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fci.renderPass = renderPass;
            fci.attachmentCount = 1;
            fci.pAttachments = attachments;
            fci.width = swapchainExtent.width;
            fci.height = swapchainExtent.height;
            fci.layers = 1;

            res = vkCreateFramebuffer(device, &fci, nullptr, &swapchainFramebuffers[i]);
            if (res != VK_SUCCESS) {
                LOGE("vkCreateFramebuffer failed for swapchain framebuffer %zu: %d", i, res);
                return false;
            }
        }
    }

    ensureRenderFinishedSemaphores(actualImageCount);
    pushConstantsDirty = true;
    return true;
}

void VulkanRenderer::destroySwapchain() {
    flushAsync();
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (device != VK_NULL_HANDLE) {
        for (auto fb : swapchainFramebuffers) {
            if (fb != VK_NULL_HANDLE) {
                vkDestroyFramebuffer(device, fb, nullptr);
            }
        }
        swapchainFramebuffers.clear();

        for (auto iv : swapchainImageViews) {
            if (iv != VK_NULL_HANDLE) {
                vkDestroyImageView(device, iv, nullptr);
            }
        }
        swapchainImageViews.clear();
        swapchainImages.clear();

        if (swapchain != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(device, swapchain, nullptr);
            swapchain = VK_NULL_HANDLE;
        }

    }
}

bool VulkanRenderer::createRenderPass() {
    VkDevice device = VulkanContext::getInstance().getDevice();

    VkAttachmentDescription colorAttachment {};
    colorAttachment.format = swapchainFormat;
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference colorRef {};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass {};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;

    VkSubpassDependency dependency {};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.srcAccessMask = 0;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpInfo {};
    rpInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpInfo.attachmentCount = 1;
    rpInfo.pAttachments = &colorAttachment;
    rpInfo.subpassCount = 1;
    rpInfo.pSubpasses = &subpass;
    rpInfo.dependencyCount = 1;
    rpInfo.pDependencies = &dependency;

    VkResult res = vkCreateRenderPass(device, &rpInfo, nullptr, &renderPass);
    if (res != VK_SUCCESS) {
        LOGE("vkCreateRenderPass failed: %d", res);
        return false;
    }
    return true;
}

bool VulkanRenderer::createPipeline() {
    VkDevice device = VulkanContext::getInstance().getDevice();

    VkDescriptorSetLayoutBinding binding {};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo dslInfo {};
    dslInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslInfo.bindingCount = 1;
    dslInfo.pBindings = &binding;
    if (pushDescriptorSupported) {
        dslInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    }

    VkResult res = vkCreateDescriptorSetLayout(device, &dslInfo, nullptr, &descriptorSetLayout);
    if (res != VK_SUCCESS) {
        LOGE("vkCreateDescriptorSetLayout failed: %d", res);
        return false;
    }

    VkPushConstantRange pcr {};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(PushConstants);

    VkPipelineLayoutCreateInfo plInfo {};
    plInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plInfo.setLayoutCount = 1;
    plInfo.pSetLayouts = &descriptorSetLayout;
    plInfo.pushConstantRangeCount = 1;
    plInfo.pPushConstantRanges = &pcr;

    res = vkCreatePipelineLayout(device, &plInfo, nullptr, &pipelineLayout);
    if (res != VK_SUCCESS) {
        LOGE("vkCreatePipelineLayout failed: %d", res);
        return false;
    }

    VkShaderModuleCreateInfo vertSmInfo {};
    vertSmInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    vertSmInfo.codeSize = quad_vert_spv_size;
    vertSmInfo.pCode = quad_vert_spv;
    VkShaderModule vertModule = VK_NULL_HANDLE;
    res = vkCreateShaderModule(device, &vertSmInfo, nullptr, &vertModule);
    if (res != VK_SUCCESS) {
        LOGE("vkCreateShaderModule (vert) failed: %d", res);
        return false;
    }

    VkShaderModuleCreateInfo fragSmInfo {};
    fragSmInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    fragSmInfo.codeSize = quad_frag_spv_size;
    fragSmInfo.pCode = quad_frag_spv;
    VkShaderModule fragModule = VK_NULL_HANDLE;
    res = vkCreateShaderModule(device, &fragSmInfo, nullptr, &fragModule);
    if (res != VK_SUCCESS) {
        LOGE("vkCreateShaderModule (frag) failed: %d", res);
        vkDestroyShaderModule(device, vertModule, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo shaderStages[2] = {};
    shaderStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    shaderStages[0].module = vertModule;
    shaderStages[0].pName = "main";

    shaderStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    shaderStages[1].module = fragModule;
    shaderStages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertexInputInfo {};
    vertexInputInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo inputAssembly {};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    inputAssembly.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo viewportState {};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rasterizer {};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizer.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisampling {};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState colorBlendAttachment {};
    colorBlendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    colorBlendAttachment.blendEnable = VK_FALSE;

    VkPipelineColorBlendStateCreateInfo colorBlending {};
    colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlending.attachmentCount = 1;
    colorBlending.pAttachments = &colorBlendAttachment;

    VkDynamicState dynamicStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamicState {};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo pipelineInfo {};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = shaderStages;
    pipelineInfo.pVertexInputState = &vertexInputInfo;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pColorBlendState = &colorBlending;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = pipelineLayout;
    VkPipelineRenderingCreateInfoKHR renderingCreateInfo {};
    if (dynamicRenderingSupported) {
        renderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
        renderingCreateInfo.colorAttachmentCount = 1;
        renderingCreateInfo.pColorAttachmentFormats = &swapchainFormat;
        pipelineInfo.renderPass = VK_NULL_HANDLE;
        pipelineInfo.pNext = &renderingCreateInfo;
    } else {
        pipelineInfo.renderPass = renderPass;
        pipelineInfo.subpass = 0;
    }

    auto compileStart = std::chrono::steady_clock::now();
    res = vkCreateGraphicsPipelines(device, pipelineCache, 1, &pipelineInfo, nullptr, &pipeline);
    auto compileEnd = std::chrono::steady_clock::now();
    vkDestroyShaderModule(device, vertModule, nullptr);
    vkDestroyShaderModule(device, fragModule, nullptr);

    if (res != VK_SUCCESS) {
        LOGE("vkCreateGraphicsPipelines failed: %d", res);
        if (res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY) {
            LOGE("CRITICAL: Out of memory creating graphics pipeline");
            VulkanContext::getInstance().logMemoryBudget();
        }
        return false;
    }
    pipelineCacheDirty = true;
    double compileMs = std::chrono::duration<double, std::milli>(compileEnd - compileStart).count();
    LRDStats::notePipelineCompile(compileMs);
    LOGI("Compiled Vulkan graphics pipeline in %.2f ms", compileMs);
    return true;
}

bool VulkanRenderer::createDescriptorObjects() {
    VkDevice device = VulkanContext::getInstance().getDevice();

    VkSamplerCreateInfo samplerLinearInfo {};
    samplerLinearInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerLinearInfo.magFilter = VK_FILTER_LINEAR;
    samplerLinearInfo.minFilter = VK_FILTER_LINEAR;
    samplerLinearInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerLinearInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerLinearInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerLinearInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

    VkResult res = vkCreateSampler(device, &samplerLinearInfo, nullptr, &samplerLinear);
    if (res != VK_SUCCESS) {
        LOGE("vkCreateSampler (linear) failed: %d", res);
        return false;
    }

    VkSamplerCreateInfo samplerNearestInfo {};
    samplerNearestInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerNearestInfo.magFilter = VK_FILTER_NEAREST;
    samplerNearestInfo.minFilter = VK_FILTER_NEAREST;
    samplerNearestInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerNearestInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerNearestInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerNearestInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

    res = vkCreateSampler(device, &samplerNearestInfo, nullptr, &samplerNearest);
    if (res != VK_SUCCESS) {
        LOGE("vkCreateSampler (nearest) failed: %d", res);
        return false;
    }

    if (pushDescriptorSupported) {
        LOGI("Push descriptors supported: bypassing descriptor pool and set allocation");
        return true;
    }

    VkDescriptorPoolSize poolSize {};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = MAX_FRAMES_IN_FLIGHT * 4;

    VkDescriptorPoolCreateInfo poolInfo {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    poolInfo.maxSets = MAX_FRAMES_IN_FLIGHT * 4;

    res = vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptorPool);
    if (res != VK_SUCCESS) {
        LOGE("vkCreateDescriptorPool failed: %d", res);
        if (res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY) {
            LOGE("CRITICAL: Out of memory creating descriptor pool");
            VulkanContext::getInstance().logMemoryBudget();
        }
        return false;
    }

    descriptorSets.resize(MAX_FRAMES_IN_FLIGHT);
    std::vector<VkDescriptorSetLayout> layouts(MAX_FRAMES_IN_FLIGHT, descriptorSetLayout);
    VkDescriptorSetAllocateInfo allocInfo {};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = descriptorPool;
    allocInfo.descriptorSetCount = MAX_FRAMES_IN_FLIGHT;
    allocInfo.pSetLayouts = layouts.data();

    res = vkAllocateDescriptorSets(device, &allocInfo, descriptorSets.data());
    if (res != VK_SUCCESS) {
        LOGE("vkAllocateDescriptorSets failed: %d", res);
        if (res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY) {
            LOGE("CRITICAL: Out of memory allocating descriptor sets");
            VulkanContext::getInstance().logMemoryBudget();
        }
        return false;
    }

    return true;
}

bool VulkanRenderer::createCommandBuffers() {
    VkDevice device = VulkanContext::getInstance().getDevice();
    uint32_t queueFamilyIndex = VulkanContext::getInstance().getQueueFamilyIndex();

    VkCommandPoolCreateInfo cpInfo {};
    cpInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpInfo.queueFamilyIndex = queueFamilyIndex;
    cpInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        VkResult res = vkCreateCommandPool(device, &cpInfo, nullptr, &commandPools[i]);
        if (res != VK_SUCCESS) {
            LOGE("vkCreateCommandPool failed for frame %u: %d", i, res);
            return false;
        }

        VkCommandBufferAllocateInfo cbai {};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = commandPools[i];
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;

        res = vkAllocateCommandBuffers(device, &cbai, &commandBuffers[i]);
        if (res != VK_SUCCESS) {
            LOGE("vkAllocateCommandBuffers failed for frame %u: %d", i, res);
            return false;
        }
    }

    return true;
}

bool VulkanRenderer::createSyncObjects() {
    VkDevice device = VulkanContext::getInstance().getDevice();

    VkSemaphoreCreateInfo sci {};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        if (vkCreateSemaphore(device, &sci, nullptr, &imageAvailableSemaphores[i]) != VK_SUCCESS) {
            LOGE("vkCreateSemaphore failed for frame %u", i);
            return false;
        }
    }
    return true;
}

void VulkanRenderer::recomputePushConstants() {
    DrawParams params = computeDrawParams(getContentBounds(), sourceCrop, currentTransform, swapchainExtent);
    cachedPush = params.push;
    cachedScissor = params.scissor;
    isLetterboxed = params.letterboxed;
}

VulkanRenderer::DrawParams VulkanRenderer::computeDrawParams(
    Rect visible,
    Rect crop,
    VkSurfaceTransformFlagBitsKHR transform,
    VkExtent2D extent
) {
    // The quad covers the whole frame; only [crop] of it lands on the visible box and the
    // scissor clips the rest.
    float scaleX = visible.getWidth() / crop.getWidth();
    float scaleY = visible.getHeight() / crop.getHeight();
    float frameX = visible.getX() - crop.getX() * scaleX;
    float frameY = visible.getY() - crop.getY() * scaleY;
    float logicalOffsetX = frameX * 2.0f + scaleX - 1.0f;
    float logicalOffsetY = frameY * 2.0f + scaleY - 1.0f;

    float cosTheta = 1.0f;
    float sinTheta = 0.0f;

    switch (transform) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:
            cosTheta = 0.0f;
            sinTheta = 1.0f;
            break;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR:
            cosTheta = -1.0f;
            sinTheta = 0.0f;
            break;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR:
            cosTheta = 0.0f;
            sinTheta = -1.0f;
            break;
        case VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR:
        default:
            cosTheta = 1.0f;
            sinTheta = 0.0f;
            break;
    }

    DrawParams params;
    // Matrix column 0 = (m00, m10), column 1 = (m01, m11)
    params.push.transform[0] = scaleX * cosTheta;
    params.push.transform[1] = scaleX * sinTheta;
    params.push.transform[2] = -scaleY * sinTheta;
    params.push.transform[3] = scaleY * cosTheta;

    params.push.offset[0] = logicalOffsetX * cosTheta - logicalOffsetY * sinTheta;
    params.push.offset[1] = logicalOffsetX * sinTheta + logicalOffsetY * cosTheta;

    // Visible box in swapchain pixels, after the same pre-rotation.
    float xs[2] = { visible.getX() * 2.0f - 1.0f, (visible.getX() + visible.getWidth()) * 2.0f - 1.0f };
    float ys[2] = { visible.getY() * 2.0f - 1.0f, (visible.getY() + visible.getHeight()) * 2.0f - 1.0f };
    float minX = 1.0f, maxX = -1.0f, minY = 1.0f, maxY = -1.0f;
    for (float x : xs) {
        for (float y : ys) {
            float px = x * cosTheta - y * sinTheta;
            float py = x * sinTheta + y * cosTheta;
            minX = std::min(minX, px);
            maxX = std::max(maxX, px);
            minY = std::min(minY, py);
            maxY = std::max(maxY, py);
        }
    }
    auto toPixel = [](float ndc, uint32_t size) {
        return static_cast<int32_t>(std::lround((std::clamp(ndc, -1.0f, 1.0f) + 1.0f) * 0.5f * static_cast<float>(size)));
    };
    int32_t left = toPixel(minX, extent.width);
    int32_t top = toPixel(minY, extent.height);
    params.scissor.offset = { left, top };
    params.scissor.extent = {
        static_cast<uint32_t>(std::max(0, toPixel(maxX, extent.width) - left)),
        static_cast<uint32_t>(std::max(0, toPixel(maxY, extent.height) - top))
    };

    const bool cropped = crop.getX() != 0.0f || crop.getY() != 0.0f ||
                         crop.getWidth() != 1.0f || crop.getHeight() != 1.0f;
    params.letterboxed = cropped || visible.getWidth() < 0.999f || visible.getHeight() < 0.999f;
    return params;
}

void VulkanRenderer::recordOutput(
    VkCommandBuffer cmd,
    const OutputTarget& target,
    const struct retro_vulkan_image* image,
    VkSampler sampler,
    VkImageLayout imageLayout
) {
    const DrawParams& params = *target.params;
    auto drawQuad = [&]() {
        if (image == nullptr || image->image_view == VK_NULL_HANDLE) return;
        VkViewport vp { 0.0f, 0.0f, static_cast<float>(target.extent.width), static_cast<float>(target.extent.height), 0.0f, 1.0f };
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &params.scissor);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

        if (pushDescriptorSupported && pfnCmdPushDescriptorSetKHR != nullptr) {
            VkDescriptorImageInfo imageInfo {};
            imageInfo.sampler = sampler;
            imageInfo.imageView = image->image_view;
            imageInfo.imageLayout = imageLayout;

            VkWriteDescriptorSet write {};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = VK_NULL_HANDLE;
            write.dstBinding = 0;
            write.dstArrayElement = 0;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &imageInfo;

            pfnCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &write);
        } else {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &descriptorSets[currentFrame], 0, nullptr);
        }

        vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(PushConstants), &params.push);
        vkCmdDraw(cmd, 6, 1, 0, 0);
    };

    if (dynamicRenderingSupported && pfnCmdBeginRendering != nullptr) {
        // Modern VK_KHR_dynamic_rendering path: bypasses VkRenderPass and VkFramebuffer allocations
        VkImageMemoryBarrier attachBarrier {};
        attachBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        attachBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachBarrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        attachBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        attachBarrier.image = target.image;
        attachBarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        attachBarrier.subresourceRange.baseMipLevel = 0;
        attachBarrier.subresourceRange.levelCount = 1;
        attachBarrier.subresourceRange.baseArrayLayer = 0;
        attachBarrier.subresourceRange.layerCount = 1;
        attachBarrier.srcAccessMask = 0;
        attachBarrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            0,
            0, nullptr,
            0, nullptr,
            1, &attachBarrier
        );

        VkRenderingAttachmentInfoKHR colorAttachment {};
        colorAttachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR;
        colorAttachment.imageView = target.view;
        colorAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        // TBDR optimization: DONT_CARE bypasses clearing on-chip GMEM tile memory on full-bleed quads
        colorAttachment.loadOp = params.letterboxed ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        colorAttachment.clearValue = { {{ 0.0f, 0.0f, 0.0f, 1.0f }} };

        VkRenderingInfoKHR renderingInfo {};
        renderingInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO_KHR;
        renderingInfo.renderArea.offset = { 0, 0 };
        renderingInfo.renderArea.extent = target.extent;
        renderingInfo.layerCount = 1;
        renderingInfo.colorAttachmentCount = 1;
        renderingInfo.pColorAttachments = &colorAttachment;

        pfnCmdBeginRendering(cmd, &renderingInfo);
        drawQuad();
        pfnCmdEndRendering(cmd);

        // Transition swapchain image from COLOR_ATTACHMENT_OPTIMAL to PRESENT_SRC_KHR
        VkImageMemoryBarrier presentBarrier {};
        presentBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        presentBarrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        presentBarrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        presentBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        presentBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        presentBarrier.image = target.image;
        presentBarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        presentBarrier.subresourceRange.baseMipLevel = 0;
        presentBarrier.subresourceRange.levelCount = 1;
        presentBarrier.subresourceRange.baseArrayLayer = 0;
        presentBarrier.subresourceRange.layerCount = 1;
        presentBarrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        presentBarrier.dstAccessMask = 0;

        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0,
            0, nullptr,
            0, nullptr,
            1, &presentBarrier
        );
    } else {
        // Fallback VkRenderPassBeginInfo path
        VkClearValue clearColor = { {{ 0.0f, 0.0f, 0.0f, 1.0f }} };
        VkRenderPassBeginInfo rpbi {};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = renderPass;
        rpbi.framebuffer = target.framebuffer;
        rpbi.renderArea.offset = { 0, 0 };
        rpbi.renderArea.extent = target.extent;
        rpbi.clearValueCount = 1;
        rpbi.pClearValues = &clearColor;

        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        drawQuad();
        vkCmdEndRenderPass(cmd);
    }
}

void VulkanRenderer::applyPendingOutputs() {
    bool changed = false;
    ANativeWindow* window = nullptr;
    Rect crop(0.0f, 0.0f, 1.0f, 1.0f);
    {
        std::lock_guard<std::mutex> lock(outputsMutex);
        if (pendingSecondary) {
            changed = true;
            window = pendingSecondaryWindow;
            crop = pendingSecondaryCrop;
            pendingSecondary = false;
            pendingSecondaryWindow = nullptr;
        }
    }

    if (changed) {
        secondary.crop = (crop.getWidth() > 0.0f && crop.getHeight() > 0.0f) ? crop : Rect(0.0f, 0.0f, 1.0f, 1.0f);
        if (window != secondary.window) {
            if (secondary.window != nullptr) {
                waitQueueIdleLocked();
                destroySecondaryOutput();
            }
            if (window != nullptr && !createSecondaryOutput(window)) {
                LOGE("Secondary output: could not be created, staying on the main screen only");
                destroySecondaryOutput();
            }
        }
        if (window != nullptr) {
            ANativeWindow_release(window);
        }
    }

    if (secondary.lost) {
        LOGW("Secondary output: surface lost");
        waitQueueIdleLocked();
        destroySecondaryOutput();
    } else if (secondary.needsRecreate && secondary.surface != VK_NULL_HANDLE) {
        waitQueueIdleLocked();
        destroySecondarySwapchain();
        if (createSecondarySwapchain()) {
            secondary.needsRecreate = false;
        } else {
            destroySecondaryOutput();
        }
    }
}

bool VulkanRenderer::createSecondaryOutput(ANativeWindow* window) {
    VkInstance instance = VulkanContext::getInstance().getInstanceHandle();
    VkPhysicalDevice gpu = VulkanContext::getInstance().getGpu();
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (instance == VK_NULL_HANDLE || gpu == VK_NULL_HANDLE || device == VK_NULL_HANDLE) {
        return false;
    }

    ANativeWindow_acquire(window);
    secondary.window = window;

    VkAndroidSurfaceCreateInfoKHR createInfo {};
    createInfo.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    createInfo.window = window;
    VkResult res = vkCreateAndroidSurfaceKHR(instance, &createInfo, nullptr, &secondary.surface);
    if (res != VK_SUCCESS) {
        LOGE("Secondary output: vkCreateAndroidSurfaceKHR failed: %d", res);
        secondary.surface = VK_NULL_HANDLE;
        return false;
    }

    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(gpu, VulkanContext::getInstance().getQueueFamilyIndex(), secondary.surface, &supported);
    if (!supported) {
        LOGW("Secondary output: queue family does not report present support; trying anyway");
    }

    VkSemaphoreCreateInfo sci {};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (auto& semaphore : secondary.imageAvailable) {
        if (vkCreateSemaphore(device, &sci, nullptr, &semaphore) != VK_SUCCESS) {
            semaphore = VK_NULL_HANDLE;
            return false;
        }
    }

    if (!createSecondarySwapchain()) {
        return false;
    }
    LOGI("Secondary output attached: %u x %u", secondary.extent.width, secondary.extent.height);
    isDirtyFlag = true;
    return true;
}

bool VulkanRenderer::createSecondarySwapchain() {
    VkPhysicalDevice gpu = VulkanContext::getInstance().getGpu();
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (secondary.surface == VK_NULL_HANDLE || device == VK_NULL_HANDLE) {
        return false;
    }

    VkSurfaceCapabilitiesKHR caps {};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, secondary.surface, &caps) != VK_SUCCESS) {
        return false;
    }

    // The pipeline (and render pass) are built for the main swapchain's format, so the second
    // screen has to use the same one.
    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, secondary.surface, &formatCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, secondary.surface, &formatCount, formats.data());
    auto format = std::find_if(formats.begin(), formats.end(), [this](const VkSurfaceFormatKHR& f) {
        return f.format == swapchainFormat;
    });
    if (format == formats.end()) {
        LOGE("Secondary output: surface does not support format %d", swapchainFormat);
        return false;
    }

    secondary.transform = caps.currentTransform;
    if (caps.currentExtent.width != 0xFFFFFFFF && caps.currentExtent.width > 0) {
        secondary.extent = caps.currentExtent;
    } else {
        uint32_t w = static_cast<uint32_t>(std::max(1, ANativeWindow_getWidth(secondary.window)));
        uint32_t h = static_cast<uint32_t>(std::max(1, ANativeWindow_getHeight(secondary.window)));
        secondary.extent.width = std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width);
        secondary.extent.height = std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (secondary.extent.width == 0 || secondary.extent.height == 0) {
        return false;
    }

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount) {
        imageCount = caps.maxImageCount;
    }

    uint32_t presentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, secondary.surface, &presentModeCount, nullptr);
    std::vector<VkPresentModeKHR> presentModes(presentModeCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, secondary.surface, &presentModeCount, presentModes.data());
    const bool hasMailbox = std::find(presentModes.begin(), presentModes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != presentModes.end();

    VkSwapchainCreateInfoKHR sci {};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = secondary.surface;
    sci.minImageCount = imageCount;
    sci.imageFormat = format->format;
    sci.imageColorSpace = format->colorSpace;
    sci.imageExtent = secondary.extent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = secondary.transform;
    sci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)
                         ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = hasMailbox ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;

    VkResult res = vkCreateSwapchainKHR(device, &sci, nullptr, &secondary.swapchain);
    if (res != VK_SUCCESS) {
        LOGE("Secondary output: vkCreateSwapchainKHR failed: %d", res);
        secondary.swapchain = VK_NULL_HANDLE;
        return false;
    }

    uint32_t count = 0;
    vkGetSwapchainImagesKHR(device, secondary.swapchain, &count, nullptr);
    secondary.images.resize(count);
    vkGetSwapchainImagesKHR(device, secondary.swapchain, &count, secondary.images.data());

    secondary.views.assign(count, VK_NULL_HANDLE);
    secondary.renderFinished.assign(count, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo semaphoreInfo {};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (uint32_t i = 0; i < count; ++i) {
        VkImageViewCreateInfo ivci {};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = secondary.images[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = format->format;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.layerCount = 1;
        if (vkCreateImageView(device, &ivci, nullptr, &secondary.views[i]) != VK_SUCCESS ||
            vkCreateSemaphore(device, &semaphoreInfo, nullptr, &secondary.renderFinished[i]) != VK_SUCCESS) {
            LOGE("Secondary output: could not create resources for image %u", i);
            return false;
        }
    }

    if (!dynamicRenderingSupported && renderPass != VK_NULL_HANDLE) {
        secondary.framebuffers.assign(count, VK_NULL_HANDLE);
        for (uint32_t i = 0; i < count; ++i) {
            VkFramebufferCreateInfo fci {};
            fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fci.renderPass = renderPass;
            fci.attachmentCount = 1;
            fci.pAttachments = &secondary.views[i];
            fci.width = secondary.extent.width;
            fci.height = secondary.extent.height;
            fci.layers = 1;
            if (vkCreateFramebuffer(device, &fci, nullptr, &secondary.framebuffers[i]) != VK_SUCCESS) {
                LOGE("Secondary output: vkCreateFramebuffer failed for image %u", i);
                return false;
            }
        }
    }
    return true;
}

void VulkanRenderer::destroySecondarySwapchain() {
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (device != VK_NULL_HANDLE) {
        for (auto framebuffer : secondary.framebuffers) {
            if (framebuffer != VK_NULL_HANDLE) vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
        for (auto view : secondary.views) {
            if (view != VK_NULL_HANDLE) vkDestroyImageView(device, view, nullptr);
        }
        for (auto semaphore : secondary.renderFinished) {
            if (semaphore != VK_NULL_HANDLE) vkDestroySemaphore(device, semaphore, nullptr);
        }
        if (secondary.swapchain != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(device, secondary.swapchain, nullptr);
        }
    }
    secondary.framebuffers.clear();
    secondary.views.clear();
    secondary.renderFinished.clear();
    secondary.images.clear();
    secondary.swapchain = VK_NULL_HANDLE;
}

void VulkanRenderer::destroySecondaryOutput() {
    destroySecondarySwapchain();
    VkDevice device = VulkanContext::getInstance().getDevice();
    for (auto& semaphore : secondary.imageAvailable) {
        if (semaphore != VK_NULL_HANDLE && device != VK_NULL_HANDLE) vkDestroySemaphore(device, semaphore, nullptr);
        semaphore = VK_NULL_HANDLE;
    }
    VkInstance instance = VulkanContext::getInstance().getInstanceHandle();
    if (secondary.surface != VK_NULL_HANDLE && instance != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance, secondary.surface, nullptr);
    }
    secondary.surface = VK_NULL_HANDLE;
    if (secondary.window != nullptr) {
        ANativeWindow_release(secondary.window);
        secondary.window = nullptr;
    }
    secondary.needsRecreate = false;
    secondary.lost = false;
}

bool VulkanRenderer::renderFrame() {
    isDirtyFlag = false;
    if (!initialized) {
        if (!initialize()) {
            return false;
        }
    }

    VkDevice device = VulkanContext::getInstance().getDevice();
    if (device == VK_NULL_HANDLE || swapchain == VK_NULL_HANDLE) {
        return false;
    }

    // Recreate only after acquire/present reports the surface changed, or after
    // a failed submit. Querying surface caps every frame races BufferQueue.
    if (needsRecreate) {
        waitQueueIdleLocked();
        destroySwapchain();
        if (!createSwapchain()) {
            return false;
        }
        needsRecreate = false;
    }

    applyPendingOutputs();

    // Wait on this slot's fence. Resetting is deferred until submission to avoid deadlock if acquire fails.
    VulkanContext::getInstance().waitForSyncFence();

    // Collect GPU timestamp query results from this slot's prior execution
    if (timestampsSupported && timestampQueryPool != VK_NULL_HANDLE && queryInFlight[currentFrame]) {
        uint64_t timestamps[2] = { 0, 0 };
        VkResult queryRes = vkGetQueryPoolResults(
            device,
            timestampQueryPool,
            currentFrame * 2,
            2,
            sizeof(timestamps),
            timestamps,
            sizeof(uint64_t),
            VK_QUERY_RESULT_64_BIT
        );
        if (queryRes == VK_SUCCESS) {
            uint64_t mask = (timestampValidBits == 64) ? ~0ULL : ((1ULL << timestampValidBits) - 1ULL);
            uint64_t delta = (timestamps[1] - timestamps[0]) & mask;
            lastGpuTimeMs = static_cast<double>(delta) * static_cast<double>(timestampPeriod) / 1e6;
        }
        queryInFlight[currentFrame] = false;
    }

    uint32_t imageIndex = 0;
    VkResult res = vkAcquireNextImageKHR(
        device,
        swapchain,
        UINT64_MAX,
        imageAvailableSemaphores[currentFrame],
        VK_NULL_HANDLE,
        &imageIndex
    );

    const bool suboptimal = res == VK_SUBOPTIMAL_KHR;
    if (res == VK_ERROR_OUT_OF_DATE_KHR || res == VK_ERROR_SURFACE_LOST_KHR) {
        // The acquire did not signal a semaphore. Recreate before the next frame.
        needsRecreate = true;
        return false;
    }
    if (res == VK_ERROR_DEVICE_LOST) {
        LOGE("CRITICAL: Vulkan Device Lost (VK_ERROR_DEVICE_LOST) in vkAcquireNextImageKHR");
        return false;
    }
    if (res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY) {
        LOGE("CRITICAL: Vulkan Out of Memory (%d) in vkAcquireNextImageKHR", res);
        VulkanContext::getInstance().logMemoryBudget();
        return false;
    }
    if (res != VK_SUCCESS && !suboptimal) {
        LOGE("vkAcquireNextImageKHR failed: %d", res);
        return false;
    }
    if (imageIndex >= renderFinishedSemaphores.size() ||
        renderFinishedSemaphores[imageIndex] == VK_NULL_HANDLE) {
        LOGE("Missing present semaphore for swapchain image %u", imageIndex);
        return false;
    }

    // The second screen must never stall the main one: skip it for this frame if no image is free.
    bool drawSecondary = false;
    uint32_t secondaryIndex = 0;
    if (secondary.swapchain != VK_NULL_HANDLE && !secondary.needsRecreate && !secondary.lost) {
        VkResult secRes = vkAcquireNextImageKHR(
            device,
            secondary.swapchain,
            0,
            secondary.imageAvailable[currentFrame],
            VK_NULL_HANDLE,
            &secondaryIndex
        );
        if (secRes == VK_SUCCESS || secRes == VK_SUBOPTIMAL_KHR) {
            drawSecondary = secondaryIndex < secondary.renderFinished.size() &&
                            secondary.renderFinished[secondaryIndex] != VK_NULL_HANDLE;
            if (secRes == VK_SUBOPTIMAL_KHR) secondary.needsRecreate = true;
        } else if (secRes == VK_ERROR_OUT_OF_DATE_KHR) {
            secondary.needsRecreate = true;
        } else if (secRes == VK_ERROR_SURFACE_LOST_KHR) {
            secondary.lost = true;
        }
    }

    const struct retro_vulkan_image* currentImage = VulkanContext::getInstance().getCurrentImage();
    static uint32_t s_renderLogCount = 0;
    if (s_renderLogCount++ % 60 == 0) {
        LOGV("VulkanRenderer::renderFrame [frame %u]: currentImage=%p, view=%p, swapchainExtent=%ux%u",
             s_renderLogCount,
             currentImage,
             currentImage ? (void*)(uintptr_t)currentImage->image_view : nullptr,
             swapchainExtent.width, swapchainExtent.height);
    }
    VkSampler activeSampler = useLinearFiltering ? samplerLinear : samplerNearest;
    VkImageLayout targetLayout = (currentImage != nullptr && currentImage->image_layout != VK_IMAGE_LAYOUT_UNDEFINED)
                                 ? currentImage->image_layout
                                 : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    if (currentImage != nullptr && currentImage->image_view != VK_NULL_HANDLE) {
        // A core can destroy and recreate a view with the same numeric handle. Handle
        // equality says nothing about its lifetime, so rewrite the descriptor after this
        // frame slot's fence has completed. Push descriptors already bind each draw.
        if (!pushDescriptorSupported || pfnCmdPushDescriptorSetKHR == nullptr) {
            VkDescriptorImageInfo imageInfo {};
            imageInfo.sampler = activeSampler;
            imageInfo.imageView = currentImage->image_view;
            imageInfo.imageLayout = targetLayout;

            VkWriteDescriptorSet write {};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = descriptorSets[currentFrame];
            write.dstBinding = 0;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &imageInfo;

            vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        }
    }

    if (pushConstantsDirty) {
        recomputePushConstants();
        pushConstantsDirty = false;
    }

    VkCommandBuffer cmd = commandBuffers[currentFrame];
    vkResetCommandPool(device, commandPools[currentFrame], 0);

    VkCommandBufferBeginInfo bi {};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);

    if (timestampsSupported && timestampQueryPool != VK_NULL_HANDLE) {
        vkCmdResetQueryPool(cmd, timestampQueryPool, currentFrame * 2, 2);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestampQueryPool, currentFrame * 2);
    }

    // Libretro Vulkan spec: ensure image layout is transitioned to SHADER_READ_ONLY_OPTIMAL
    // This activates Qualcomm Adreno UBWC (Universal Bandwidth Compression) hardware decompression
    if (currentImage != nullptr && currentImage->image_view != VK_NULL_HANDLE) {
        if (currentImage->create_info.image != VK_NULL_HANDLE &&
            currentImage->image_layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            VkImageMemoryBarrier barrier {};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.oldLayout = currentImage->image_layout;
            barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = currentImage->create_info.image;
            barrier.subresourceRange = currentImage->create_info.subresourceRange;
            if (barrier.subresourceRange.aspectMask == 0) {
                barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                barrier.subresourceRange.levelCount = 1;
                barrier.subresourceRange.layerCount = 1;
            }
            barrier.srcAccessMask = (currentImage->image_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
                                    ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

            vkCmdPipelineBarrier(
                cmd,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                0,
                0, nullptr,
                0, nullptr,
                1, &barrier
            );
            targetLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
    }

    DrawParams mainParams;
    mainParams.push = cachedPush;
    mainParams.scissor = cachedScissor;
    mainParams.letterboxed = isLetterboxed;

    OutputTarget mainTarget;
    mainTarget.image = swapchainImages[imageIndex];
    mainTarget.view = swapchainImageViews[imageIndex];
    mainTarget.framebuffer = imageIndex < swapchainFramebuffers.size() ? swapchainFramebuffers[imageIndex] : VK_NULL_HANDLE;
    mainTarget.extent = swapchainExtent;
    mainTarget.params = &mainParams;
    recordOutput(cmd, mainTarget, currentImage, activeSampler, targetLayout);

    if (drawSecondary) {
        secondary.params = computeDrawParams(
            fitContent(
                static_cast<float>(secondary.transform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)
                                   ? secondary.extent.height : secondary.extent.width),
                static_cast<float>(secondary.transform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)
                                   ? secondary.extent.width : secondary.extent.height),
                (currentAspectRatio > 0.0f ? currentAspectRatio : 4.0f / 3.0f) * secondary.crop.getWidth() / secondary.crop.getHeight(),
                Rect(0.0f, 0.0f, 1.0f, 1.0f),
                false,
                0
            ),
            secondary.crop,
            secondary.transform,
            secondary.extent
        );
        OutputTarget secondaryTarget;
        secondaryTarget.image = secondary.images[secondaryIndex];
        secondaryTarget.view = secondary.views[secondaryIndex];
        secondaryTarget.framebuffer = secondaryIndex < secondary.framebuffers.size() ? secondary.framebuffers[secondaryIndex] : VK_NULL_HANDLE;
        secondaryTarget.extent = secondary.extent;
        secondaryTarget.params = &secondary.params;
        recordOutput(cmd, secondaryTarget, currentImage, activeSampler, targetLayout);
    }

    if (timestampsSupported && timestampQueryPool != VK_NULL_HANDLE) {
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestampQueryPool, currentFrame * 2 + 1);
        queryInFlight[currentFrame] = true;
    }

    vkEndCommandBuffer(cmd);

    // Build wait and signal semaphores using fixed-size stack arrays (zero per-frame heap allocations)
    constexpr size_t MAX_SUBMIT_SEMAPHORES = 16;
    constexpr size_t MAX_SUBMIT_CMD_BUFFERS = 16;

    VkSemaphore waitSems[MAX_SUBMIT_SEMAPHORES];
    VkPipelineStageFlags waitStages[MAX_SUBMIT_SEMAPHORES];
    uint32_t waitCount = 0;

    waitSems[waitCount] = imageAvailableSemaphores[currentFrame];
    waitStages[waitCount] = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    waitCount++;

    if (drawSecondary) {
        waitSems[waitCount] = secondary.imageAvailable[currentFrame];
        waitStages[waitCount] = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        waitCount++;
    }

    const auto& contextWaitSems = VulkanContext::getInstance().getWaitSemaphores();
    for (auto sem : contextWaitSems) {
        if (sem != VK_NULL_HANDLE && waitCount < MAX_SUBMIT_SEMAPHORES) {
            waitSems[waitCount] = sem;
            waitStages[waitCount] = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            waitCount++;
        }
    }

    VkSemaphore signalSems[MAX_SUBMIT_SEMAPHORES];
    uint32_t signalCount = 0;
    signalSems[signalCount++] = renderFinishedSemaphores[imageIndex];
    if (drawSecondary) {
        signalSems[signalCount++] = secondary.renderFinished[secondaryIndex];
    }

    VkSemaphore coreSignal = VulkanContext::getInstance().getSignalSemaphore();
    if (coreSignal != VK_NULL_HANDLE && signalCount < MAX_SUBMIT_SEMAPHORES) {
        signalSems[signalCount++] = coreSignal;
    }

    VkCommandBuffer allCmdBuffers[MAX_SUBMIT_CMD_BUFFERS];
    uint32_t cmdCount = 0;
    const auto& contextCmds = VulkanContext::getInstance().getCoreCommandBuffers();
    for (auto coreCmd : contextCmds) {
        if (coreCmd != VK_NULL_HANDLE && cmdCount < (MAX_SUBMIT_CMD_BUFFERS - 1)) {
            allCmdBuffers[cmdCount++] = coreCmd;
        }
    }
    allCmdBuffers[cmdCount++] = cmd;

    VkFence currentSyncFence = VulkanContext::getInstance().getCurrentSyncFence();
    VkQueue queue = VulkanContext::getInstance().getQueue();

    if (synchronization2Supported && pfnQueueSubmit2 != nullptr) {
        VkSemaphoreSubmitInfoKHR waitInfos[MAX_SUBMIT_SEMAPHORES];
        for (uint32_t i = 0; i < waitCount; ++i) {
            waitInfos[i].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO_KHR;
            waitInfos[i].pNext = nullptr;
            waitInfos[i].semaphore = waitSems[i];
            waitInfos[i].value = 0;
            // These legacy stage bits share their values with the synchronization2 ones.
            waitInfos[i].stageMask = static_cast<VkPipelineStageFlags2KHR>(waitStages[i]);
            waitInfos[i].deviceIndex = 0;
        }

        VkSemaphoreSubmitInfoKHR signalInfos[MAX_SUBMIT_SEMAPHORES];
        for (uint32_t i = 0; i < signalCount; ++i) {
            signalInfos[i].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO_KHR;
            signalInfos[i].pNext = nullptr;
            signalInfos[i].semaphore = signalSems[i];
            signalInfos[i].value = 0;
            signalInfos[i].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT_KHR;
            signalInfos[i].deviceIndex = 0;
        }

        VkCommandBufferSubmitInfoKHR cmdInfos[MAX_SUBMIT_CMD_BUFFERS];
        for (uint32_t i = 0; i < cmdCount; ++i) {
            cmdInfos[i].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO_KHR;
            cmdInfos[i].pNext = nullptr;
            cmdInfos[i].commandBuffer = allCmdBuffers[i];
            cmdInfos[i].deviceMask = 0;
        }

        VkSubmitInfo2KHR si2 {};
        si2.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2_KHR;
        si2.waitSemaphoreInfoCount = waitCount;
        si2.pWaitSemaphoreInfos = waitInfos;
        si2.commandBufferInfoCount = cmdCount;
        si2.pCommandBufferInfos = cmdInfos;
        si2.signalSemaphoreInfoCount = signalCount;
        si2.pSignalSemaphoreInfos = signalInfos;

        {
            std::lock_guard<std::mutex> lock(VulkanContext::getInstance().getQueueMutex());
            VulkanContext::getInstance().resetSyncFence();
            res = pfnQueueSubmit2(queue, 1, &si2, currentSyncFence);
            if (res != VK_SUCCESS) {
                LOGE("vkQueueSubmit2KHR failed: %d", res);
                if (res == VK_ERROR_DEVICE_LOST) {
                    LOGE("CRITICAL: Vulkan Device Lost (VK_ERROR_DEVICE_LOST) in vkQueueSubmit2KHR");
                } else if (res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY) {
                    LOGE("CRITICAL: Vulkan Out of Memory (%d) in vkQueueSubmit2KHR", res);
                    VulkanContext::getInstance().logMemoryBudget();
                } else {
                    needsRecreate = true;
                    vkQueueWaitIdle(queue);
                    if (imageAvailableSemaphores[currentFrame] != VK_NULL_HANDLE) {
                        vkDestroySemaphore(device, imageAvailableSemaphores[currentFrame], nullptr);
                        imageAvailableSemaphores[currentFrame] = VK_NULL_HANDLE;
                    }
                    VkSemaphoreCreateInfo replacement {};
                    replacement.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
                    vkCreateSemaphore(device, &replacement, nullptr, &imageAvailableSemaphores[currentFrame]);
                }
                // An acquired but unsubmitted second-screen image can't be reused safely.
                if (drawSecondary) secondary.lost = true;
                return false;
            }
            VulkanContext::getInstance().setCurrentFenceInFlight();
        }
    } else {
        VkSubmitInfo si {};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.waitSemaphoreCount = waitCount;
        si.pWaitSemaphores = waitSems;
        si.pWaitDstStageMask = waitStages;
        si.commandBufferCount = cmdCount;
        si.pCommandBuffers = allCmdBuffers;
        si.signalSemaphoreCount = signalCount;
        si.pSignalSemaphores = signalSems;

        {
            std::lock_guard<std::mutex> lock(VulkanContext::getInstance().getQueueMutex());
            VulkanContext::getInstance().resetSyncFence();
            res = vkQueueSubmit(queue, 1, &si, currentSyncFence);
            if (res != VK_SUCCESS) {
                LOGE("vkQueueSubmit failed: %d", res);
                if (res == VK_ERROR_DEVICE_LOST) {
                    LOGE("CRITICAL: Vulkan Device Lost (VK_ERROR_DEVICE_LOST) in vkQueueSubmit");
                } else if (res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY) {
                    LOGE("CRITICAL: Vulkan Out of Memory (%d) in vkQueueSubmit", res);
                    VulkanContext::getInstance().logMemoryBudget();
                } else {
                    needsRecreate = true;
                    vkQueueWaitIdle(queue);
                    if (imageAvailableSemaphores[currentFrame] != VK_NULL_HANDLE) {
                        vkDestroySemaphore(device, imageAvailableSemaphores[currentFrame], nullptr);
                        imageAvailableSemaphores[currentFrame] = VK_NULL_HANDLE;
                    }
                    VkSemaphoreCreateInfo replacement {};
                    replacement.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
                    vkCreateSemaphore(device, &replacement, nullptr, &imageAvailableSemaphores[currentFrame]);
                }
                // An acquired but unsubmitted second-screen image can't be reused safely.
                if (drawSecondary) secondary.lost = true;
                return false;
            }
            VulkanContext::getInstance().setCurrentFenceInFlight();
        }
    }
    // queueMutex is released here! Core threads (e.g. Dolphin/Aether/Cemu MTGS worker threads) can submit immediately.

    VkPresentInfoKHR pi {};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &renderFinishedSemaphores[imageIndex];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain;
    pi.pImageIndices = &imageIndex;

    VkQueue presentQueue = VulkanContext::getInstance().getPresentationQueue();
    if (presentQueue == VK_NULL_HANDLE) {
        presentQueue = queue;
    }

    // Present the swapchain image to the display.
    // vkQueuePresentKHR can block in FIFO mode, so with a dedicated present queue it runs without
    // queueMutex and core threads (PS2 MTGS, Cemu Latte) keep submitting. When the present queue is
    // the core's own queue, Vulkan requires calls on it to be externally synchronized: presenting
    // while a core thread submits is undefined behaviour, so that case must take the lock.
    const bool presentQueueShared = presentQueue == queue;
    std::unique_lock<std::mutex> presentLock(VulkanContext::getInstance().getQueueMutex(), std::defer_lock);
    if (presentQueueShared) presentLock.lock();
    res = vkQueuePresentKHR(presentQueue, &pi);
    if (presentLock.owns_lock()) presentLock.unlock();

    if (suboptimal || res == VK_ERROR_OUT_OF_DATE_KHR || res == VK_SUBOPTIMAL_KHR || res == VK_ERROR_SURFACE_LOST_KHR) {
        needsRecreate = true;
    } else if (res == VK_ERROR_DEVICE_LOST) {
        LOGE("CRITICAL: Vulkan Device Lost (VK_ERROR_DEVICE_LOST) in vkQueuePresentKHR");
    } else if (res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY) {
        LOGE("CRITICAL: Vulkan Out of Memory (%d) in vkQueuePresentKHR", res);
        VulkanContext::getInstance().logMemoryBudget();
    }

    if (drawSecondary) {
        VkPresentInfoKHR secondaryPresent {};
        secondaryPresent.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        secondaryPresent.waitSemaphoreCount = 1;
        secondaryPresent.pWaitSemaphores = &secondary.renderFinished[secondaryIndex];
        secondaryPresent.swapchainCount = 1;
        secondaryPresent.pSwapchains = &secondary.swapchain;
        secondaryPresent.pImageIndices = &secondaryIndex;
        if (presentQueueShared) presentLock.lock();
        VkResult secRes = vkQueuePresentKHR(presentQueue, &secondaryPresent);
        if (presentLock.owns_lock()) presentLock.unlock();
        if (secRes == VK_ERROR_OUT_OF_DATE_KHR || secRes == VK_SUBOPTIMAL_KHR) {
            secondary.needsRecreate = true;
        } else if (secRes == VK_ERROR_SURFACE_LOST_KHR) {
            secondary.lost = true;
        }
    }

    currentFrame = (currentFrame + 1) % MAX_FRAMES_IN_FLIGHT;
    VulkanContext::getInstance().clearPerFrameState();
    VulkanContext::getInstance().advanceSyncIndex();

    return true;
}

void VulkanRenderer::initTimestampQueries() {
    VkPhysicalDevice gpu = VulkanContext::getInstance().getGpu();
    VkDevice device = VulkanContext::getInstance().getDevice();
    uint32_t queueFamilyIndex = VulkanContext::getInstance().getQueueFamilyIndex();
    if (gpu == VK_NULL_HANDLE || device == VK_NULL_HANDLE) {
        return;
    }

    VkPhysicalDeviceProperties props {};
    vkGetPhysicalDeviceProperties(gpu, &props);
    timestampPeriod = props.limits.timestampPeriod;

    uint32_t queueCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &queueCount, nullptr);
    std::vector<VkQueueFamilyProperties> queueProps(queueCount);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &queueCount, queueProps.data());

    if (queueFamilyIndex < queueCount) {
        timestampValidBits = queueProps[queueFamilyIndex].timestampValidBits;
    }

    timestampsSupported = (timestampValidBits > 0) && (timestampPeriod > 0.0f);
    if (timestampsSupported) {
        VkQueryPoolCreateInfo qpci {};
        qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = MAX_FRAMES_IN_FLIGHT * 2;
        VkResult res = vkCreateQueryPool(device, &qpci, nullptr, &timestampQueryPool);
        if (res != VK_SUCCESS) {
            LOGW("Failed to create timestamp query pool: %d", res);
            timestampsSupported = false;
            timestampQueryPool = VK_NULL_HANDLE;
        } else {
            LOGI("Vulkan timestamp queries enabled (period: %.2f ns, valid bits: %u)",
                 timestampPeriod, timestampValidBits);
        }
    } else {
        LOGI("Vulkan timestamp queries not supported by device/queue (valid bits: %u, period: %.2f)",
             timestampValidBits, timestampPeriod);
    }
}

void VulkanRenderer::cleanupTimestampQueries() {
    VkDevice device = VulkanContext::getInstance().getDevice();
    if (device != VK_NULL_HANDLE && timestampQueryPool != VK_NULL_HANDLE) {
        vkDestroyQueryPool(device, timestampQueryPool, nullptr);
        timestampQueryPool = VK_NULL_HANDLE;
    }
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        queryInFlight[i] = false;
    }
    lastGpuTimeMs = -1.0;
    timestampsSupported = false;
}

void VulkanRenderer::setAsyncPresentation(bool enabled) {
    if (asyncPresentation == enabled) return;
    flushAsync();
    asyncPresentation = enabled;
}

void VulkanRenderer::startAsyncWorker() {
    if (asyncWorkerRunning) return;
    asyncWorkerRunning = true;
    asyncFramePending = false;
    asyncFrameInFlight = false;
    asyncWorkerThread = std::thread(&VulkanRenderer::asyncWorkerLoop, this);
}

void VulkanRenderer::stopAsyncWorker() {
    if (!asyncWorkerRunning) return;
    {
        std::lock_guard<std::mutex> lock(asyncMutex);
        asyncWorkerRunning = false;
        asyncFramePending = false;
        asyncCv.notify_all();
    }
    if (asyncWorkerThread.joinable()) {
        asyncWorkerThread.join();
    }
}

void VulkanRenderer::asyncWorkerLoop() {
    pthread_setname_np(pthread_self(), "VulkanPresent");
    ADPFManager::getInstance().registerThread(gettid());

    while (asyncWorkerRunning) {
        {
            std::unique_lock<std::mutex> lock(asyncMutex);
            asyncCv.wait(lock, [this]() {
                return !asyncWorkerRunning || asyncFramePending.load();
            });
            if (!asyncWorkerRunning) break;
            asyncFramePending = false;
            asyncFrameInFlight = true;
        }

        renderFrame();

        {
            std::lock_guard<std::mutex> lock(asyncMutex);
            asyncFrameInFlight = false;
            asyncDoneCv.notify_all();
        }
    }

    ADPFManager::getInstance().unregisterThread(gettid());
}

void VulkanRenderer::requestRenderAsync() {
    if (!asyncPresentation || !asyncWorkerRunning) {
        renderFrame();
        return;
    }

    {
        std::unique_lock<std::mutex> lock(asyncMutex);
        // Wait for prior frame presentation to finish with timeout so presentation never permanently hangs emulation
        if (!asyncDoneCv.wait_for(lock, std::chrono::milliseconds(33), [this]() {
            return !asyncFrameInFlight.load() && !asyncFramePending.load();
        })) {
            LOGW("VulkanRenderer::requestRenderAsync timeout waiting for prior presentation");
        }

        asyncFramePending = true;
        asyncCv.notify_one();
    }
}

void VulkanRenderer::flushAsync() {
    if (!asyncWorkerRunning) return;
    std::unique_lock<std::mutex> lock(asyncMutex);
    if (!asyncDoneCv.wait_for(lock, std::chrono::milliseconds(50), [this]() {
        return !asyncFrameInFlight.load() && !asyncFramePending.load();
    })) {
        LOGW("VulkanRenderer::flushAsync timeout waiting for presentation worker");
    }
}

} // namespace libretrodroid

