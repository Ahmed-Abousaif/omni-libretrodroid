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

#ifndef LIBRETRODROID_LIBRETRODROID_H
#define LIBRETRODROID_LIBRETRODROID_H

#include <jni.h>

#include <EGL/egl.h>

#include <string>
#include <vector>
#include <unordered_set>
#include <mutex>
#include <memory>
#include <optional>
#include <functional>
#include <atomic>
#include <array>

#include "log.h"
#include "core.h"
#include "audio.h"
#include "video.h"
#include "renderers/renderer.h"
#include "fpssync.h"
#include "input.h"
#include "rumble.h"
#include "shadermanager.h"
#include "utils/javautils.h"
#include "environment.h"
#include "vfs/vfsfile.h"
#include "renderers/es3/framebufferrenderer.h"
#include "renderers/es2/imagerendereres2.h"
#include "renderers/es3/imagerendereres3.h"
#include "vulkan/vulkancontext.h"
#include "renderers/vulkan/vulkanrenderer.h"
#include "utils/rect.h"
#include "screenparts.h"

namespace libretrodroid {

class LibretroDroid {
public:
    static LibretroDroid& getInstance()
    {
        static LibretroDroid instance;
        return instance;
    }
    LibretroDroid(LibretroDroid const&) = delete;
    void operator=(LibretroDroid const&) = delete;

    Rect setViewport(Rect viewportRect, bool stretch = false);

private:
    LibretroDroid() {}

public:
    void setCheat(unsigned index, bool enabled, const std::string& code);
    void resetCheat();

    std::pair<int8_t*, size_t> serializeState();
    bool unserializeState(int8_t *data, size_t size);

    std::pair<int8_t *, size_t> serializeSRAM();
    jboolean unserializeSRAM(int8_t *data, size_t size);

    void setSurface(ANativeWindow* window);
    void onSurfaceCreated();
    void onSurfaceChanged(unsigned int width, unsigned int height);
    void onSurfaceDestroyed();

    void create(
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
        bool allowFrameCatchUp,
        std::optional<ImmersiveMode::Config> immersiveModeConfig,
        const std::string& language
    );
    void resume();
    void step();
    void pause();
    void destroy();

    void reset();

    void loadGameFromPath(const std::string &gamePath);
    void loadGameFromBytes(const int8_t *data, size_t size);
    void loadGameFromVirtualFiles(std::vector<VFSFile> virtualFiles);

    void onKeyEvent(unsigned int port, int action, int keyCode);
    void onKeyboardEvent(bool down, unsigned key, uint32_t character, uint16_t modifiers);
    void onMotionEvent(unsigned int port, unsigned int source, float xAxis, float yAxis);
    void onTouchEvent(float xAxis, float yAxis);
    /** What the core would read from input_state right now (0 while input is inactive). */
    int16_t readInputState(unsigned port, unsigned device, unsigned index, unsigned id);

    void refreshAspectRatio();
    float getAspectRatio();

    bool requiresVideoRefresh() const;
    void clearRequiresVideoRefresh();

    std::vector<Variable> getVariables();
    void updateVariable(const Variable& variable);

    std::vector<std::vector<struct Controller>> getControllers();
    void setControllerType(unsigned int port, unsigned int type);

    int availableDisks();
    int currentDisk();
    void changeDisk(unsigned int index);

    void setRumbleEnabled(bool enabled);

    void setScreenRefreshRate(float refreshRate) { pendingRefreshRate.store(refreshRate); }

    /** The game's frame rate if it changed since the last call, otherwise 0. */
    float takeContentFrameRateChange();
    void setNonBlockingVulkanPresent(bool enabled);
    void setAsyncVulkanPresentation(bool enabled);
    bool isAsyncVulkanPresentation() const;
    bool isRumbleEnabled() const;
    void handleRumbleUpdates(const std::function<void(int, float, float)> &handler);

    void setFrameSpeed(double speed);

    void setAudioEnabled(bool enabled);

    void setShaderConfig(ShaderManager::Config shaderConfig);

    void setCacheDirectory(const std::string& cacheDir);
    const std::string& getCacheDirectory() const { return cacheDirectory; }

    void onTrimMemory(int level);

    void setViewportAlignment(unsigned int viewportAlignment);

    /**
     * Dual-screen split: the main surface shows [primaryCrop] of each frame and [secondaryWindow]
     * (if any) shows [secondaryCrop]. Crops are normalized with a top-left origin. Takes over the
     * window reference. Thread-safe; applied on the render thread.
     */
    void setDualScreenOutputs(Rect primaryCrop, ANativeWindow* secondaryWindow, Rect secondaryCrop);
    /** Touch on the secondary output, normalized to its picture; outside [0, 1] releases. */
    void onSecondaryTouchEvent(float x, float y);

    /**
     * Draws each of [parts] at its own place inside the viewport instead of the frame in one piece.
     * Ignored while the main surface shows a crop or a secondary window is attached. Empty turns it
     * off. Call it on the render thread.
     */
    void setScreenParts(ScreenParts parts);

    void resetGlobalVariables();

    void* getCoreMemoryData(unsigned id);
    size_t getCoreMemorySize(unsigned id);
    const std::string& getCoreLibraryName() const { return coreLibraryName; }
    const std::string& getCoreLibraryVersion() const { return coreLibraryVersion; }

    // Handle callbacks
    void handleVideoRefresh(const void *data, unsigned width, unsigned height, size_t pitch);
    size_t handleAudioCallback(const int16_t* data, size_t frames);
    int16_t handleSetInputState(unsigned port, unsigned device, unsigned index, unsigned id);
    uintptr_t handleGetCurrentFrameBuffer();

private:
    void applyDualScreenOutputs();
    /** Needs [outputsLock]. */
    void applyScreenParts();
    void updateAudioSampleRateMultiplier();
    void updateAudioTimeStretch();
    void applyScreenRefreshRate();
    void configureTiming(double coreFps, double coreSampleRate);
    void applySystemTimingChange();
    float findDefaultAspectRatio(const retro_system_av_info &system_av_info);
    void afterGameLoad();
    void flushAudioSamples();

protected:
    static void callback_hw_video_refresh(const void *data, unsigned width, unsigned height, size_t pitch);
    static size_t callback_set_audio_sample_batch(const int16_t* data, size_t frames);
    static void callback_audio_sample(int16_t left, int16_t right);
    static int16_t callback_set_input_state(unsigned port, unsigned device, unsigned index, unsigned id);
    static uintptr_t callback_get_current_framebuffer();
    static void callback_retro_set_input_poll();

private:
    // Game speed multiplier. Fractions below 1 skip core frames; frameSpeedRemainder carries the leftover.
    double frameSpeed = 1.0;
    double frameSpeedRemainder = 0.0;
    bool smoothGameBoySound = true;
    std::atomic<bool> audioEnabled { true };
    bool preferLowLatencyAudio = false;
    bool rumbleEnabled = false;

    ShaderManager::Config fragmentShaderConfig = ShaderManager::Config {
        ShaderManager::Type::SHADER_DEFAULT, { }
    };

    std::mutex outputsLock;
    bool outputsDirty = false;
    Rect primaryCrop = Rect(0.0F, 0.0F, 1.0F, 1.0F);
    ANativeWindow* secondaryWindow = nullptr;
    Rect secondaryCrop = Rect(0.0F, 0.0F, 1.0F, 1.0F);
    /** What was asked for, and what is drawn now. Render thread only. */
    ScreenParts screenParts;
    ScreenParts activeScreenParts;

    Rect viewportRect = Rect(0.0F, 0.0F, 1.0F, 1.0F);
    unsigned int viewportAlignment = V_ALIGN_CENTER;
    bool stretchViewport = false;
    std::string cacheDirectory;
    std::atomic<float> pendingRefreshRate { 0.0f };
    double reportedContentFps = 0.0;
    bool exactFrameTiming = false;
    float screenRefreshRate = 60.0;
    int openglESVersion = 2;
    bool skipDuplicateFrames = false;
    bool allowFrameCatchUp = true;
    bool nonBlockingVulkanPresent = false;
    bool asyncVulkanPresentation = true;
    bool immersiveModeEnabled = false;
    ImmersiveMode::Config immersiveModeConfig {};

    float defaultAspectRatio = 1.0;
    bool dirtyVideo = false;

    std::mutex coreLock;

    std::unique_ptr<Core> core;
    std::atomic<bool> coreGameLoaded { false };
    std::unique_ptr<Audio> audio;
    std::mutex audioLock;
    bool audioRunning = false;
    double contentFps = 0.0;
    double contentSampleRate = 0.0;
    double appliedTimeStretch = 1.0;
    std::array<int16_t, 128> pendingAudioSamples;
    size_t pendingAudioFrames = 0;
    std::unique_ptr<Video> video;
    std::unique_ptr<VulkanRenderer> vulkanRenderer;
    std::unique_ptr<FPSSync> fpsSync;
    // One Input for the whole process. Both views write to it straight from the UI thread, so it
    // must never be freed under a caller the way the old per-resume unique_ptr was; pause and
    // resume flip inputActive and clear it instead. Input guards its own state with a mutex.
    Input input;
    std::atomic<bool> inputActive{false};
    std::unique_ptr<Rumble> rumble;
    std::string coreLibraryName;
    std::string coreLibraryVersion;
};

} //namespace libretrodroid

#endif //LIBRETRODROID_LIBRETRODROID_H
