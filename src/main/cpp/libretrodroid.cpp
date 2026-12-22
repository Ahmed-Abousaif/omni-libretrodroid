/*
 *     Copyright (C) 2019  Filippo Scognamiglio
 *
 *     This program is free software: you can redistribute it and/or modify
 *     it under the terms of the GNU General Public License as published by
 *     the Free Software Foundation, either version 3 of the License, or
 *     (at your option) any later version.
 *
 *     This program is distributed in the hope that it will be useful,
 *     but WITHOUT ANY WARRANTY; without even the implied warranty of
 *     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *     GNU General Public License for more details.
 *
 *     You should have received a copy of the GNU General Public License
 *     along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <jni.h>
#include <sys/resource.h>

#include <EGL/egl.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>
#include <vector>
#include <unordered_set>

#include "libretrodroid.h"
#include "utils/libretrodroidexception.h"
#include "log.h"
#include "core.h"
#include "audio.h"
#include "video.h"
#include "renderers/renderer.h"
#include "fpssync.h"
#include "stats.h"
#include "input.h"
#include "rumble.h"
#include "shadermanager.h"
#include "utils/javautils.h"
#include "environment.h"
#include "renderers/es3/framebufferrenderer.h"
#include "renderers/es2/imagerendereres2.h"
#include "renderers/es3/imagerendereres3.h"
#include "utils/utils.h"
#include "utils/rect.h"
#include "errorcodes.h"
#include "vfs/vfs.h"
#include "utils/adpf.h"
#include "nativehooks.h"

namespace libretrodroid {

void notifyAfterFrameHook();
void notifyAfterResetHook();
void notifyMemoryMapChangedHook();
void notifyBeforeUnloadHook();

uintptr_t LibretroDroid::callback_get_current_framebuffer() {
    return LibretroDroid::getInstance().handleGetCurrentFrameBuffer();
}

void LibretroDroid::callback_hw_video_refresh(
    const void *data,
    unsigned width,
    unsigned height,
    size_t pitch
) {
    LibretroDroid::getInstance().handleVideoRefresh(data, width, height, pitch);
}

void LibretroDroid::callback_audio_sample(int16_t left, int16_t right) {
    auto& droid = getInstance();
    const auto offset = droid.pendingAudioFrames++ * 2;
    droid.pendingAudioSamples[offset] = left;
    droid.pendingAudioSamples[offset + 1] = right;
    if (droid.pendingAudioFrames * 2 == droid.pendingAudioSamples.size()) droid.flushAudioSamples();
}

size_t LibretroDroid::callback_set_audio_sample_batch(const int16_t *data, size_t frames) {
    return LibretroDroid::getInstance().handleAudioCallback(data, frames);
}

void LibretroDroid::callback_retro_set_input_poll() {
    // Do nothing in here...
}

int16_t LibretroDroid::callback_set_input_state(
    unsigned int port,
    unsigned int device,
    unsigned int index,
    unsigned int id
) {
    return LibretroDroid::getInstance().handleSetInputState(port, device, index, id);
}

// Pacing can switch between display and software clocks after the stream is built (Vulkan MAILBOX).
void LibretroDroid::updateAudioTimeStretch() {
    if (!fpsSync) return;
    const double stretch = fpsSync->getTimeStretchFactor();
    if (stretch == appliedTimeStretch) return;
    std::lock_guard<std::mutex> lock(audioLock);
    appliedTimeStretch = stretch;
    if (audio) audio->setTimeStretch(stretch);
}

void LibretroDroid::updateAudioSampleRateMultiplier() {
    // setFrameSpeed calls this from the UI thread while configureTiming may replace the stream.
    std::lock_guard<std::mutex> lock(audioLock);
    if (audio) {
        audio->setPlaybackSpeed(frameSpeed);
    }
}

// Builds frame pacing and the audio stream for the core's frame rate and sample rate.
// Runs at game load and again whenever the core reports new timing through SET_SYSTEM_AV_INFO.
void LibretroDroid::configureTiming(double coreFps, double coreSampleRate) {
    contentFps = coreFps;
    contentSampleRate = coreSampleRate;

    Audio::Profile audioProfile = Audio::Profile::Legacy;
    // mGBA can emulate other hardware. Only the Game Boy family's native cadence opts in.
    if (std::abs(coreFps - 59.7275) < 0.01 && coreSampleRate > 0.0) {
        if (coreLibraryName == "Gambatte") audioProfile = Audio::Profile::GameBoy;
        if (coreLibraryName == "mGBA") audioProfile = Audio::Profile::GameBoyAdvance;
    }
    exactFrameTiming = audioProfile != Audio::Profile::Legacy;
    fpsSync = std::make_unique<FPSSync>(coreFps, screenRefreshRate, exactFrameTiming);
    if (fpsSync->usesExactContentRate()) {
        LOGI("Handheld audio: %s at %.6f fps, %.0f Hz native audio", coreLibraryName.c_str(), coreFps, coreSampleRate);
    }
    const auto inputSampleRate = static_cast<int32_t>(std::lround(coreSampleRate));

    {
        std::lock_guard<std::mutex> lock(audioLock);
        // Drop the old stream before opening the new one so two Oboe streams never play at once.
        audio = nullptr;
        audio = std::make_unique<Audio>(
            inputSampleRate,
            coreFps,
            preferLowLatencyAudio,
            audioProfile
        );
        audio->setGameBoySmoothing(smoothGameBoySound);
        appliedTimeStretch = fpsSync->getTimeStretchFactor();
        audio->setTimeStretch(appliedTimeStretch);
        if (audioRunning) audio->start();
    }
    updateAudioSampleRateMultiplier();

    VulkanContext::getInstance().setTargetFrameRate(static_cast<float>(coreFps));
}

// The display can change its rate after the game asks for its own, or in a battery saver.
void LibretroDroid::applyScreenRefreshRate() {
    const float refreshRate = pendingRefreshRate.exchange(0.0f);
    if (!fpsSync || refreshRate <= 0.0f || std::abs(refreshRate - screenRefreshRate) < 0.5f) return;
    LOGI("Screen refresh rate changed: %.2f -> %.2f Hz", screenRefreshRate, refreshRate);
    screenRefreshRate = refreshRate;
    // The audio stream stays; updateAudioTimeStretch() follows the new pacing.
    fpsSync = std::make_unique<FPSSync>(contentFps, screenRefreshRate, exactFrameTiming);
}

float LibretroDroid::takeContentFrameRateChange() {
    if (contentFps == reportedContentFps) return 0.0f;
    reportedContentFps = contentFps;
    return static_cast<float>(contentFps);
}

void LibretroDroid::applySystemTimingChange() {
    auto& environment = Environment::getInstance();
    if (!environment.isSystemTimingUpdated()) return;
    environment.clearSystemTimingUpdated();

    const double fps = environment.getSystemTimingFps();
    const double sampleRate = environment.getSystemTimingSampleRate();
    // Cores often repeat SET_SYSTEM_AV_INFO for a geometry change alone; only a real timing change rebuilds.
    if (std::abs(fps - contentFps) < 0.001 && std::abs(sampleRate - contentSampleRate) < 0.5) return;

    LOGI("Core timing changed: %.4f fps / %.0f Hz -> %.4f fps / %.0f Hz",
         contentFps, contentSampleRate, fps, sampleRate);
    configureTiming(fps, sampleRate);
    frameSpeedRemainder = 0.0;
    ADPFManager::getInstance().updateTargetDuration(static_cast<int64_t>(1e9 / fps));
}

// TODO... Do we really need this?
void LibretroDroid::resetGlobalVariables() {
    coreGameLoaded.store(false, std::memory_order_release);
    core = nullptr;
    audio = nullptr;
    audioRunning = false;
    contentFps = 0.0;
    contentSampleRate = 0.0;
    reportedContentFps = 0.0;
    pendingRefreshRate = 0.0f;
    pendingAudioFrames = 0;
    video = nullptr;
    vulkanRenderer = nullptr;
    fpsSync = nullptr;
    inputActive.store(false, std::memory_order_release);
    input.reset();
    rumble = nullptr;
    nonBlockingVulkanPresent = false;
    smoothGameBoySound = true;
}

int LibretroDroid::availableDisks() {
    return Environment::getInstance().getRetroDiskControlCallback() != nullptr
           ? Environment::getInstance().getRetroDiskControlCallback()->get_num_images()
           : 0;
}

int LibretroDroid::currentDisk() {
    return Environment::getInstance().getRetroDiskControlCallback() != nullptr
           ? Environment::getInstance().getRetroDiskControlCallback()->get_image_index()
           : 0;
}

void LibretroDroid::changeDisk(unsigned int index) {
    if (Environment::getInstance().getRetroDiskControlCallback() == nullptr) {
        LOGE("Cannot swap disk. This platform does not support it.");
        return;
    }

    if (index < 0 || index >= Environment::getInstance().getRetroDiskControlCallback()->get_num_images()) {
        LOGE("Requested image index is not valid.");
        return;
    }

    if (Environment::getInstance().getRetroDiskControlCallback()->get_image_index() != index) {
        Environment::getInstance().getRetroDiskControlCallback()->set_eject_state(true);
        Environment::getInstance().getRetroDiskControlCallback()->set_image_index((unsigned) index);
        Environment::getInstance().getRetroDiskControlCallback()->set_eject_state(false);
    }
}

void LibretroDroid::updateVariable(const Variable& variable) {
    if (variable.key == "omnidroid_gambatte_smooth_sound") {
        smoothGameBoySound = variable.value != "off";
        if (audio) audio->setGameBoySmoothing(smoothGameBoySound);
        return;
    }
    Environment::getInstance().updateVariable(variable.key, variable.value);
}

std::vector<Variable> LibretroDroid::getVariables() {
    return Environment::getInstance().getVariables();
}

std::vector<std::vector<struct Controller>> LibretroDroid::getControllers() {
    return Environment::getInstance().getControllers();
}

void LibretroDroid::setControllerType(unsigned int port, unsigned int type) {
    core->retro_set_controller_port_device(port, type);
}

bool LibretroDroid::unserializeState(int8_t *data, size_t size) {
    std::lock_guard<std::mutex> lock(coreLock);

    if (data == nullptr || size == 0) {
        LOGE("unserializeState received null data or 0 size");
        return false;
    }

    bool result = core->retro_unserialize(data, size);
    LOGI("retro_unserialize size=%zu returned %s", size, result ? "true" : "false");
    return result;
}

JNIEXPORT jboolean JNICALL LibretroDroid::unserializeSRAM(int8_t* data, size_t size) {
    std::lock_guard<std::mutex> lock(coreLock);

    size_t sramSize = core->retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (sramSize == 0 || size == 0) {
        return true;
    }
    void *sramState = core->retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);

    if (sramState == nullptr) {
        LOGI("Cannot load SRAM: nullptr in retro_get_memory_data (core may not use SAVE_RAM)");
        return true;
    }

    if (size > sramSize) {
        LOGE("Cannot load SRAM: size mismatch (provided %zu, max %zu)", size, sramSize);
        return false;
    }

    memcpy(sramState, data, size);

    return true;
}

std::pair<int8_t*, size_t> LibretroDroid::serializeSRAM() {
    std::lock_guard<std::mutex> lock(coreLock);

    size_t size = core->retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (size == 0) {
        return std::pair(nullptr, 0);
    }
    void* sramData = core->retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    if (sramData == nullptr) {
        return std::pair(nullptr, 0);
    }

    auto* data = new int8_t[size];
    memcpy(data, (int8_t*) sramData, size);

    return std::pair(data, size);
}

void LibretroDroid::setSurface(ANativeWindow* window) {
    LOGI("LibretroDroid::setSurface %p", window);
    VulkanContext::getInstance().setNativeWindow(window);
}

void LibretroDroid::onSurfaceDestroyed() {
    LOGI("LibretroDroid::onSurfaceDestroyed");
    ADPFManager::getInstance().closeSession();
    if (vulkanRenderer) {
        vulkanRenderer->deinitialize();
        vulkanRenderer = nullptr;
    }
    VulkanContext::getInstance().destroySurface();
}

void LibretroDroid::onSurfaceChanged(unsigned int width, unsigned int height) {
    LOGD("Performing libretrodroid onSurfaceChanged %u x %u", width, height);
    if (vulkanRenderer) {
        vulkanRenderer->updateScreenSize(width, height);
    }
    if (video) {
        video->updateScreenSize(width, height);
    }
}

void LibretroDroid::onSurfaceCreated() {
    LOGD("Performing libretrodroid onSurfaceCreated");

    if (VulkanContext::getInstance().isVulkanRequested()) {
        LOGI("Initializing Vulkan rendering in onSurfaceCreated");
        if (!VulkanContext::getInstance().ensureInitialized()) {
            LOGE("Failed to ensure VulkanContext is initialized in onSurfaceCreated");
            throw LibretroDroidError("Vulkan is not available", ERROR_VULKAN_UNAVAILABLE);
        }
        vulkanRenderer = std::make_unique<VulkanRenderer>();
        vulkanRenderer->setAsyncPresentation(asyncVulkanPresentation);
        if (!cacheDirectory.empty()) {
            vulkanRenderer->setCacheDirectory(cacheDirectory);
        }
        // Chosen up front, or the first frame would have to recreate the swapchain.
        if (fpsSync) vulkanRenderer->setAllowMailbox(!fpsSync->usesVSync() || nonBlockingVulkanPresent);
        if (!vulkanRenderer->initialize()) {
            vulkanRenderer->deinitialize();
            vulkanRenderer = nullptr;
            throw LibretroDroidError("Unable to draw with Vulkan", ERROR_VULKAN_UNAVAILABLE);
        }
        vulkanRenderer->setShader(fragmentShaderConfig);
        if (immersiveModeEnabled) vulkanRenderer->setBackground(immersiveModeConfig);
        vulkanRenderer->updateAspectRatio(getAspectRatio());
        vulkanRenderer->updateViewport(viewportRect, stretchViewport);
        vulkanRenderer->updateViewportAlignment(viewportAlignment);
        {
            std::lock_guard<std::mutex> outputs(outputsLock);
            outputsDirty = true;
        }
        applyDualScreenOutputs();

        if (!VulkanContext::getInstance().isContextResetCalled()) {
            if (VulkanContext::getInstance().getContextReset() != nullptr) {
                LOGI("Calling Vulkan context_reset callback");
                VulkanContext::getInstance().getContextReset()();
                VulkanContext::getInstance().setContextResetCalled(true);
            }
        } else {
            LOGI("Vulkan context_reset already called, skipping on surface recreation");
        }
        return;
    }

    struct retro_system_av_info system_av_info {};
    core->retro_get_system_av_info(&system_av_info);

    video = nullptr;

    Video::RenderingOptions renderingOptions {
        Environment::getInstance().isUseHwAcceleration(),
        system_av_info.geometry.base_width,
        system_av_info.geometry.base_height,
        Environment::getInstance().isUseDepth(),
        Environment::getInstance().isUseStencil(),
        openglESVersion,
        Environment::getInstance().getPixelFormat()
    };

    auto newVideo = new Video(
        renderingOptions,
        fragmentShaderConfig,
        Environment::getInstance().isBottomLeftOrigin(),
        Environment::getInstance().getScreenRotation(),
        skipDuplicateFrames,
        immersiveModeEnabled,
        viewportRect,
        immersiveModeConfig,
        viewportAlignment
    );

    video = std::unique_ptr<Video>(newVideo);
    // The layout starts square; give it the game's shape now, before anyone asks for its bounds.
    video->updateAspectRatio(getAspectRatio());
    video->updateViewportSize(viewportRect, stretchViewport);
    {
        std::lock_guard<std::mutex> outputs(outputsLock);
        outputsDirty = true;
    }
    applyDualScreenOutputs();

    if (Environment::getInstance().getHwContextReset() != nullptr) {
        Environment::getInstance().getHwContextReset()();
    }

    if (video && Environment::getInstance().isUseHwAcceleration()) {
        glBindFramebuffer(GL_FRAMEBUFFER, video->getCurrentFramebuffer());
    }
}

void LibretroDroid::onMotionEvent(
    unsigned int port,
    unsigned int source,
    float xAxis,
    float yAxis
) {
    LOGD("Received motion event: %d %.2f, %.2f", source, xAxis, yAxis);
    if (inputActive.load(std::memory_order_acquire)) {
        input.onMotionEvent(port, source, xAxis, yAxis);
    }
}

void LibretroDroid::onTouchEvent(float xAxis, float yAxis) {
    LOGD("Received touch event: %.2f, %.2f", xAxis, yAxis);
    if (!inputActive.load(std::memory_order_acquire)) {
        return;
    }
    if (!activeScreenParts.empty()) {
        auto [x, y] = mapTouchToFrame(activeScreenParts, xAxis, yAxis);
        input.onMotionEvent(0, Input::MOTION_SOURCE_POINTER, x, y);
    } else if (video) {
        auto [x, y] = video->getLayout().getRelativePosition(xAxis, yAxis);
        input.onMotionEvent(0, Input::MOTION_SOURCE_POINTER, x, y);
    } else if (vulkanRenderer) {
        auto [x, y] = vulkanRenderer->getRelativePosition(xAxis, yAxis);
        input.onMotionEvent(0, Input::MOTION_SOURCE_POINTER, x, y);
    }
}

void LibretroDroid::onKeyboardEvent(bool down, unsigned key, uint32_t character, uint16_t modifiers) {
    if (inputActive.load(std::memory_order_acquire)) input.onKeyboardEvent(down, key, character, modifiers);
}

void LibretroDroid::onKeyEvent(unsigned int port, int action, int keyCode) {
    LOGD("Received key event with action (%d) and keycode (%d)", action, keyCode);
    if (inputActive.load(std::memory_order_acquire)) {
        input.onKeyEvent(port, action, keyCode);
    }
}

void LibretroDroid::create(
    unsigned int GLESVersion,
    const std::string& soFilePath,
    const std::string& systemDir,
    const std::string& savesDir,
    std::vector<Variable> variables,
    const ShaderManager::Config& shaderConfig,
    float refreshRate,
    bool lowLatencyAudio,
    bool enableVirtualFileSystem,
    bool enableMicrophone,
    bool duplicateFrames,
    bool frameCatchUp,
    std::optional<ImmersiveMode::Config> immersiveModeConfig,
    const std::string& language
) {
    LOGD("Performing libretrodroid create");

    resetGlobalVariables();

    Environment::getInstance().initialize(systemDir, savesDir, &callback_get_current_framebuffer);
    Environment::getInstance().setLanguage(language);
    Environment::getInstance().setEnableVirtualFileSystem(enableVirtualFileSystem);
    Environment::getInstance().setEnableMicrophone(enableMicrophone);

    if (GLESVersion == 5) {
        LOGI("LibretroDroid created in Vulkan mode");
        VulkanContext::getInstance().initialize(true);
    }

    openglESVersion = GLESVersion;
    screenRefreshRate = refreshRate;
    skipDuplicateFrames = duplicateFrames;
    allowFrameCatchUp = frameCatchUp;
    immersiveModeEnabled = GLESVersion >= 3 && immersiveModeConfig.has_value();
    this->immersiveModeConfig = immersiveModeConfig.value_or(ImmersiveMode::Config{});
    audioEnabled = true;
    frameSpeed = 1.0;
    frameSpeedRemainder = 0.0;

    core = std::make_unique<Core>(soFilePath);

    core->retro_set_video_refresh(&callback_hw_video_refresh);
    core->retro_set_environment(&Environment::callback_environment);
    core->retro_set_audio_sample(&callback_audio_sample);
    core->retro_set_audio_sample_batch(&callback_set_audio_sample_batch);
    core->retro_set_input_poll(&callback_retro_set_input_poll);
    core->retro_set_input_state(&callback_set_input_state);

    std::for_each(variables.begin(), variables.end(), [&](const Variable& v) {
        updateVariable(v);
    });

    core->retro_init();

    preferLowLatencyAudio = lowLatencyAudio;

    // HW accelerated cores are only supported on opengles 3 or Vulkan.
    if (Environment::getInstance().isUseHwAcceleration() && openglESVersion < 3 && openglESVersion != 5) {
        throw LibretroDroidError("OpenGL ES 3 or Vulkan is required for this Core", ERROR_GL_NOT_COMPATIBLE);
    }

    fragmentShaderConfig = shaderConfig;

    rumble = std::make_unique<Rumble>();
}

void LibretroDroid::loadGameFromPath(const std::string& gamePath) {
    LOGD("Performing libretrodroid loadGameFromPath");
    if (!core) {
        LOGE("loadGameFromPath called but core is not initialized");
        throw std::runtime_error("Core is not initialized");
    }
    struct retro_system_info system_info {};
    core->retro_get_system_info(&system_info);

    struct retro_game_info game_info {};
    game_info.path = Utils::cloneToCString(gamePath);
    game_info.meta = nullptr;

    if (system_info.need_fullpath) {
        game_info.data = nullptr;
        game_info.size = 0;
    } else {
        struct Utils::ReadResult file = Utils::readFileAsBytes(gamePath);
        game_info.data = file.data;
        game_info.size = file.size;
    }

    bool result = core->retro_load_game(&game_info);
    if (!result) {
        LOGE("Cannot load game. Leaving.");
        throw std::runtime_error("Cannot load game");
    }

    afterGameLoad();
}

void LibretroDroid::loadGameFromBytes(const int8_t *data, size_t size) {
    LOGD("Performing libretrodroid loadGameFromBytes");
    if (!core) {
        LOGE("loadGameFromBytes called but core is not initialized");
        throw std::runtime_error("Core is not initialized");
    }

    struct retro_system_info system_info {};
    core->retro_get_system_info(&system_info);

    struct retro_game_info game_info {};
    game_info.path = nullptr;
    game_info.meta = nullptr;

    if (system_info.need_fullpath) {
        game_info.data = nullptr;
        game_info.size = 0;
    } else {
        game_info.data = data;
        game_info.size = size;
    }

    bool result = core->retro_load_game(&game_info);
    if (!result) {
        LOGE("Cannot load game. Leaving.");
        throw std::runtime_error("Cannot load game");
    }

    afterGameLoad();
}

void LibretroDroid::loadGameFromVirtualFiles(std::vector<VFSFile> virtualFiles) {
    LOGD("Performing libretrodroid loadGameFromVirtualFiles");
    if (!core) {
        LOGE("loadGameFromVirtualFiles called but core is not initialized");
        throw std::runtime_error("Core is not initialized");
    }
    struct retro_system_info system_info {};
    core->retro_get_system_info(&system_info);

    if (virtualFiles.empty()) {
        LOGE("Calling loadGameFromVirtualFiles without any file.");
        throw std::runtime_error("Calling loadGameFromVirtualFiles without any file.");
    }

    std::string firstFilePath = virtualFiles[0].getFileName();
    int firstFileFD = virtualFiles[0].getFD();

    bool loadUsingVFS = system_info.need_fullpath || virtualFiles.size() > 1;

    struct retro_game_info game_info {};
    game_info.path = Utils::cloneToCString(firstFilePath);
    game_info.meta = nullptr;

    if (loadUsingVFS) {
        VFS::getInstance().initialize(std::move(virtualFiles));
    }

    if (loadUsingVFS) {
        game_info.data = nullptr;
        game_info.size = 0;
    } else {
        struct Utils::ReadResult file = Utils::readFileAsBytes(firstFileFD);
        game_info.data = file.data;
        game_info.size = file.size;
    }

    bool result = core->retro_load_game(&game_info);
    if (!result) {
        LOGE("Cannot load game. Leaving.");
        throw std::runtime_error("Cannot load game");
    }

    afterGameLoad();
}

void LibretroDroid::destroy() {
    std::lock_guard<std::mutex> lock(coreLock);

    LOGD("Performing libretrodroid destroy");

    coreGameLoaded.store(false, std::memory_order_release);
    notifyBeforeUnloadHook();

    if (VulkanContext::getInstance().isVulkanRequested()) {
        if (VulkanContext::getInstance().getContextDestroy() != nullptr) {
            LOGI("Calling Vulkan context_destroy callback");
            VulkanContext::getInstance().getContextDestroy()();
        }
    } else if (Environment::getInstance().getHwContextDestroy() != nullptr) {
        Environment::getInstance().getHwContextDestroy()();
    }

    if (core) {
        core->retro_unload_game();
        core->retro_deinit();
    }

    if (vulkanRenderer) {
        vulkanRenderer->deinitialize();
        vulkanRenderer = nullptr;
    }
    if (VulkanContext::getInstance().isVulkanRequested()) {
        VulkanContext::getInstance().deinitialize();
    }

    video = nullptr;
    viewportRect = Rect(0.0f, 0.0f, 1.0f, 1.0f);
    stretchViewport = false;
    {
        std::lock_guard<std::mutex> outputs(outputsLock);
        if (secondaryWindow != nullptr) {
            ANativeWindow_release(secondaryWindow);
            secondaryWindow = nullptr;
        }
        primaryCrop = Rect(0.0f, 0.0f, 1.0f, 1.0f);
        secondaryCrop = Rect(0.0f, 0.0f, 1.0f, 1.0f);
        screenParts.clear();
        activeScreenParts.clear();
        outputsDirty = false;
    }
    core = nullptr;
    rumble = nullptr;
    fpsSync = nullptr;
    {
        std::lock_guard<std::mutex> audioGuard(audioLock);
        audio = nullptr;
    }
    audioRunning = false;
    contentFps = 0.0;
    contentSampleRate = 0.0;

    Environment::getInstance().setMemoryMapChangedCallback(nullptr);
    Environment::getInstance().deinitialize();
    coreLibraryName.clear();
    coreLibraryVersion.clear();
    VFS::getInstance().deinitialize();
}

void LibretroDroid::resume() {
    LOGD("Performing libretrodroid resume");

    input.reset();
    inputActive.store(true, std::memory_order_release);

    fpsSync->reset();
    audio->start();
    audioRunning = true;
    refreshAspectRatio();
}

void LibretroDroid::pause() {
    LOGD("Performing libretrodroid pause");
    audio->stop();
    audioRunning = false;

    if (vulkanRenderer) {
        vulkanRenderer->flushAsync();
        vulkanRenderer->savePipelineCache();
    }

    inputActive.store(false, std::memory_order_release);
    input.reset();
}

void LibretroDroid::step() {
    static thread_local bool s_prioritySet = false;
    if (!s_prioritySet) {
        setpriority(PRIO_PROCESS, 0, -16);
        s_prioritySet = true;
    }

    std::unique_lock<std::mutex> lock(coreLock);
    const auto stepStart = std::chrono::steady_clock::now();
    applyDualScreenOutputs();
    applyScreenRefreshRate();

    if (vulkanRenderer && fpsSync) {
        // FIFO present blocks inside the queue lock for a full refresh. A core
        // that submits from its own thread (PS2's CPU thread) then only gets
        // the queue between presents, and a heavy scene locks to half rate.
        // MAILBOX returns immediately; the frame wait below runs after the lock
        // is released, and only if MAILBOX was actually selected.
        vulkanRenderer->setAllowMailbox(!fpsSync->usesVSync() || nonBlockingVulkanPresent);
        fpsSync->setSoftwarePace(nonBlockingVulkanPresent || vulkanRenderer->isUsingMailbox());
    }
    updateAudioTimeStretch();

    unsigned frames = 1;
    if (fpsSync) {
        fpsSync->setMaxCatchUpFrames(allowFrameCatchUp ? 2u : 1u);
        unsigned requestedFrames = fpsSync->advanceFrames();

        // Heavy cores already spend the whole slice inside one retro_run.
        // Running a second one when late only deepens the stall.
        frames = fpsSync->usesExactContentRate() ? requestedFrames
                                                : (allowFrameCatchUp ? std::min(requestedFrames, 2u) : 1u);
    }

    const bool profiling = LRDStats::isProfilingEnabled();
    std::chrono::steady_clock::time_point runStart;
    if (profiling) {
        runStart = std::chrono::steady_clock::now();
    }

    const double scheduledRuns = frames * frameSpeed + frameSpeedRemainder;
    const auto coreRuns = static_cast<size_t>(scheduledRuns);
    frameSpeedRemainder = scheduledRuns - static_cast<double>(coreRuns);

    if (video) video->beginRefresh();
    for (size_t i = 0; i < coreRuns; i++) {
        for (const auto& event : input.takeKeyboardEvents()) {
            Environment::getInstance().dispatchKeyboardEvent(event.down, event.key, event.character, event.modifiers);
        }
        core->retro_run();
        if (pendingAudioFrames != 0) flushAudioSamples();
        notifyAfterFrameHook();
    }

    std::chrono::steady_clock::time_point renderStart;
    double runMs = 0.0;
    if (profiling) {
        auto runEnd = std::chrono::steady_clock::now();
        runMs = std::chrono::duration<double, std::milli>(runEnd - runStart).count();
        renderStart = std::chrono::steady_clock::now();
    }

    double gpuTimeMs = -1.0;
    if (vulkanRenderer) {
        const bool hasNewCoreFrame = VulkanContext::getInstance().hasNewFrame();
        const bool isRendererDirty = vulkanRenderer->isDirty();
        if (!skipDuplicateFrames || hasNewCoreFrame || isRendererDirty) {
            if (vulkanRenderer->isAsyncPresentationEnabled()) {
                vulkanRenderer->requestRenderAsync();
            } else {
                vulkanRenderer->renderFrame();
            }
            VulkanContext::getInstance().consumeNewFrame();
            if (profiling) {
                gpuTimeMs = vulkanRenderer->getLastGpuTimeMs();
            }
        }
    } else if (video && !video->drewThisRefresh()) {
        // Software cores are always drawn here. Hardware ones draw in the video callback, unless the
        // core was skipped for this refresh (slow motion, pacing) or ran without a new picture.
        // GLSurfaceView swaps buffers either way, so draw the last frame again or an older one shows.
        video->redrawLastFrame();
    }

    if (profiling) {
        const auto now = std::chrono::steady_clock::now();
        const double renderMs = std::chrono::duration<double, std::milli>(now - renderStart).count();
        static thread_local auto lastPresent = std::chrono::steady_clock::now();
        const double presentIntervalMs = std::chrono::duration<double, std::milli>(now - lastPresent).count();
        lastPresent = now;

        const double targetIntervalMs = screenRefreshRate > 0.0f ? (1000.0 / screenRefreshRate) : 16.67;
        LRDStats::noteFrame(runMs, renderMs, gpuTimeMs, presentIntervalMs, targetIntervalMs);
    }

    const auto frameWorkEnd = std::chrono::steady_clock::now();
    const int64_t workNanos = std::chrono::duration_cast<std::chrono::nanoseconds>(frameWorkEnd - stepStart).count();
    if (workNanos > 0) {
        ADPFManager::getInstance().reportActualDuration(workNanos);
    }

    if (rumble && rumbleEnabled) {
        rumble->fetchFromEnvironment();
    }

    // The core reports a new frame rate or sample rate from inside retro_run().
    applySystemTimingChange();

    // Some games override the core geometry at runtime. These fields get updated in retro_run().
    if (Environment::getInstance().isGameGeometryUpdated()) {
        Environment::getInstance().clearGameGeometryUpdated();

        if (video) {
            video->updateRendererSize(
                Environment::getInstance().getGameGeometryWidth(),
                Environment::getInstance().getGameGeometryHeight()
            );
        }
        if (vulkanRenderer) {
            vulkanRenderer->updateAspectRatio(getAspectRatio());
        }

        dirtyVideo = true;
    }

    if (video && Environment::getInstance().isScreenRotationUpdated()) {
        Environment::getInstance().clearScreenRotationUpdated();

        video->updateRotation(Environment::getInstance().getScreenRotation());
    }

    // Release coreLock before blocking on fpsSync->wait() so UI/input threads are not stalled during VSync idle wait.
    lock.unlock();

    if (fpsSync) {
        fpsSync->wait();
    }
}

float LibretroDroid::getAspectRatio() {
    float gameAspectRatio = Environment::getInstance().retrieveGameSpecificAspectRatio();
    return gameAspectRatio > 0 ? gameAspectRatio : defaultAspectRatio;
}

void LibretroDroid::refreshAspectRatio() {
    if (video) {
        video->updateAspectRatio(getAspectRatio());
    }
    if (vulkanRenderer) {
        vulkanRenderer->updateAspectRatio(getAspectRatio());
    }
}

void LibretroDroid::setRumbleEnabled(bool enabled) {
    rumbleEnabled = enabled;
}

void LibretroDroid::setNonBlockingVulkanPresent(bool enabled) {
    nonBlockingVulkanPresent = enabled;
}

void LibretroDroid::setAsyncVulkanPresentation(bool enabled) {
    asyncVulkanPresentation = enabled;
    if (vulkanRenderer) {
        vulkanRenderer->setAsyncPresentation(enabled);
    }
}

bool LibretroDroid::isAsyncVulkanPresentation() const {
    return asyncVulkanPresentation;
}

bool LibretroDroid::isRumbleEnabled() const {
    return rumbleEnabled;
}

void LibretroDroid::setFrameSpeed(double speed) {
    frameSpeed = std::clamp(speed, 0.25, 16.0);
    frameSpeedRemainder = 0.0;
    updateAudioSampleRateMultiplier();
}

void LibretroDroid::setAudioEnabled(bool enabled) {
    audioEnabled.store(enabled, std::memory_order_relaxed);
}

void LibretroDroid::setShaderConfig(ShaderManager::Config shaderConfig) {
    fragmentShaderConfig = std::move(shaderConfig);
    if (video) {
        video->updateShaderType(fragmentShaderConfig);
    }
    if (vulkanRenderer) {
        vulkanRenderer->setShader(fragmentShaderConfig);
    }
}

void LibretroDroid::setCacheDirectory(const std::string& cacheDir) {
    this->cacheDirectory = cacheDir;
    if (vulkanRenderer) {
        vulkanRenderer->setCacheDirectory(cacheDir);
    }
}

void LibretroDroid::onTrimMemory(int level) {
    LOGI("LibretroDroid::onTrimMemory level=%d", level);
    if (vulkanRenderer) {
        vulkanRenderer->onTrimMemory(level);
    }
}

void LibretroDroid::handleVideoRefresh(
    const void *data,
    unsigned int width,
    unsigned int height,
    size_t pitch
) {
    // Debug builds only: LOGV compiles away under NDEBUG.
    static uint32_t s_refreshLogCount = 0;
    if (s_refreshLogCount++ % 60 == 0) {
        LOGV("handleVideoRefresh [frame %u]: data=%p, %ux%u, pitch=%zu",
             s_refreshLogCount, data, width, height, pitch);
    }
    if (vulkanRenderer && data != nullptr) {
        vulkanRenderer->setSourceSize(width, height);
        VulkanContext::getInstance().markNewFrame();
    }
    if (video) {
        video->onNewFrame(data, width, height, pitch);

        if (video->rendersInVideoCallback()) {
            video->renderFrame();
        }
    }
}

size_t LibretroDroid::handleAudioCallback(const int16_t *data, size_t frames) {
    if (pendingAudioFrames != 0) flushAudioSamples();
    if (audio && audioEnabled.load(std::memory_order_relaxed)) {
        audio->write(data, frames);
    }
    return frames;
}

void LibretroDroid::flushAudioSamples() {
    if (audio && audioEnabled.load(std::memory_order_relaxed)) {
        audio->write(pendingAudioSamples.data(), pendingAudioFrames);
    }
    pendingAudioFrames = 0;
}

int16_t LibretroDroid::handleSetInputState(
    unsigned int port,
    unsigned int device,
    unsigned int index,
    unsigned int id
) {
    if (inputActive.load(std::memory_order_acquire)) {
        return input.getInputState(port, device, index, id);
    }
    return 0;
}

int16_t LibretroDroid::readInputState(unsigned port, unsigned device, unsigned index, unsigned id) {
    return handleSetInputState(port, device, index, id);
}

uintptr_t LibretroDroid::handleGetCurrentFrameBuffer() {
    if (video) {
        return video->getCurrentFramebuffer();
    }
    return 0;
}

void LibretroDroid::reset() {
    std::lock_guard<std::mutex> lock(coreLock);

    core->retro_reset();
    notifyAfterResetHook();
}

std::pair<int8_t*, size_t> LibretroDroid::serializeState() {
    std::lock_guard<std::mutex> lock(coreLock);

    size_t size = core->retro_serialize_size();
    if (size == 0) {
        LOGE("retro_serialize_size returned 0");
        return std::pair(nullptr, 0);
    }
    auto data = new int8_t[size];

    bool success = core->retro_serialize(data, size);
    if (!success) {
        LOGE("retro_serialize failed for size %zu", size);
        delete[] data;
        return std::pair(nullptr, 0);
    }

    LOGI("retro_serialize succeeded with size %zu", size);
    return std::pair(data, size);
}

void LibretroDroid::resetCheat() {
    std::lock_guard<std::mutex> lock(coreLock);

    core->retro_cheat_reset();
}

void LibretroDroid::setCheat(unsigned index, bool enabled, const std::string& code) {
    std::lock_guard<std::mutex> lock(coreLock);

    core->retro_cheat_set(index, enabled, Utils::cloneToCString(code));
}

bool LibretroDroid::requiresVideoRefresh() const {
    return dirtyVideo;
}

void LibretroDroid::clearRequiresVideoRefresh() {
    dirtyVideo = false;
}

void LibretroDroid::afterGameLoad() {
    Environment::getInstance().setMemoryMapChangedCallback([]() {
        notifyMemoryMapChangedHook();
    });

    struct retro_system_info sys_info {};
    core->retro_get_system_info(&sys_info);
    coreLibraryName = sys_info.library_name ? sys_info.library_name : "";
    coreLibraryVersion = sys_info.library_version ? sys_info.library_version : "";

    struct retro_system_av_info system_av_info {};
    core->retro_get_system_av_info(&system_av_info);

    configureTiming(system_av_info.timing.fps, system_av_info.timing.sample_rate);

    defaultAspectRatio = findDefaultAspectRatio(system_av_info);

    if (system_av_info.timing.fps > 0.0) {
        int64_t targetDurationNanos = static_cast<int64_t>(1e9 / system_av_info.timing.fps);
        ADPFManager::getInstance().startSession(gettid(), targetDurationNanos);
    }

    coreGameLoaded.store(true, std::memory_order_release);
    notifyMemoryMapChangedHook();
}

void* LibretroDroid::getCoreMemoryData(unsigned id) {
    // An initialized core can still be waiting for a ROM to supply its memory regions.
    return coreGameLoaded.load(std::memory_order_acquire) ? core->retro_get_memory_data(id) : nullptr;
}

size_t LibretroDroid::getCoreMemorySize(unsigned id) {
    return coreGameLoaded.load(std::memory_order_acquire) ? core->retro_get_memory_size(id) : 0;
}

float LibretroDroid::findDefaultAspectRatio(const retro_system_av_info& system_av_info) {
    float result = system_av_info.geometry.aspect_ratio;
    if (result < 0) {
        result =
            (float) system_av_info.geometry.base_width / (float) system_av_info.geometry.base_height;
    }
    return result;
}

void LibretroDroid::handleRumbleUpdates(const std::function<void(int, float, float)> &handler) {
    if (rumble && rumbleEnabled) {
        rumble->handleRumbleUpdates(handler);
    }
}

Rect LibretroDroid::setViewport(Rect viewportRect, bool stretch) {
    this->viewportRect = viewportRect;
    this->stretchViewport = stretch;
    applyDualScreenOutputs();

    if (video != nullptr) {
        video->updateViewportSize(viewportRect, stretch);
        return video->getLayout().getTouchBounds();
    }
    if (vulkanRenderer != nullptr) {
        vulkanRenderer->updateViewport(viewportRect, stretch);
        return vulkanRenderer->getContentBounds();
    }
    return viewportRect;
}

void LibretroDroid::setViewportAlignment(unsigned int viewportAlignment) {
    this->viewportAlignment = viewportAlignment;

    if (video) {
        this->video->updateViewportAlignment(viewportAlignment);
    }
    if (vulkanRenderer) {
        this->vulkanRenderer->updateViewportAlignment(viewportAlignment);
    }
}

void LibretroDroid::setDualScreenOutputs(Rect primary, ANativeWindow* window, Rect secondary) {
    std::lock_guard<std::mutex> lock(outputsLock);
    if (secondaryWindow != nullptr && secondaryWindow != window) {
        ANativeWindow_release(secondaryWindow);
    } else if (secondaryWindow != nullptr && secondaryWindow == window) {
        // Balance the reference from ANativeWindow_fromSurface; we already hold one.
        ANativeWindow_release(window);
    }
    secondaryWindow = window;
    primaryCrop = primary;
    secondaryCrop = secondary;
    outputsDirty = true;
}

void LibretroDroid::applyDualScreenOutputs() {
    std::lock_guard<std::mutex> lock(outputsLock);
    if (!outputsDirty || (!video && !vulkanRenderer)) return;
    outputsDirty = false;
    if (video) {
        video->updateSourceCrop(primaryCrop);
        video->updateSecondaryOutput(secondaryWindow, secondaryCrop);
    }
    if (vulkanRenderer) {
        vulkanRenderer->updateSourceCrop(primaryCrop);
        vulkanRenderer->updateSecondaryOutput(secondaryWindow, secondaryCrop);
    }
    applyScreenParts();
}

void LibretroDroid::setScreenParts(ScreenParts parts) {
    std::lock_guard<std::mutex> lock(outputsLock);
    if (sameParts(parts, screenParts)) return;
    screenParts = std::move(parts);
    applyScreenParts();
}

void LibretroDroid::applyScreenParts() {
    const bool wholeFrame = sameRect(primaryCrop, Rect(0.0f, 0.0f, 1.0f, 1.0f));
    activeScreenParts = secondaryWindow == nullptr && wholeFrame ? screenParts : ScreenParts {};
    if (video) video->updateScreenParts(activeScreenParts);
    if (vulkanRenderer) vulkanRenderer->updateScreenParts(activeScreenParts);
}

void LibretroDroid::onSecondaryTouchEvent(float x, float y) {
    if (!inputActive.load(std::memory_order_acquire)) return;
    if (x < 0.0f || y < 0.0f || x > 1.0f || y > 1.0f) {
        input.onMotionEvent(0, Input::MOTION_SOURCE_POINTER, -10.0f, -10.0f);
        return;
    }
    Rect crop(0.0f, 0.0f, 1.0f, 1.0f);
    {
        std::lock_guard<std::mutex> lock(outputsLock);
        crop = secondaryCrop;
    }
    input.onMotionEvent(
        0,
        Input::MOTION_SOURCE_POINTER,
        crop.getX() + x * crop.getWidth(),
        crop.getY() + y * crop.getHeight()
    );
}

} //namespace libretrodroid
