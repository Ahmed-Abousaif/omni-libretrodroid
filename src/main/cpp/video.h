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

#ifndef LIBRETRODROID_VIDEO_H
#define LIBRETRODROID_VIDEO_H

#include <GLES3/gl3.h>
#include <GLES3/gl3ext.h>
#include <EGL/egl.h>
#include <android/native_window.h>
#include <optional>
#include <array>

#include "renderers/renderer.h"
#include "shadermanager.h"
#include "utils/rect.h"
#include "immersivemode.h"
#include "videolayout.h"
#include "screenparts.h"

namespace libretrodroid {

class Video {
public:

    struct RenderingOptions {
        bool hardwareAccelerated = false;
        unsigned int width;
        unsigned int height;
        bool useDepth;
        bool useStencil;
        int openglESVersion;
        int pixelFormat;
    };

    struct ShaderChainEntry {
        GLint gProgram = 0;
        GLint gvPositionHandle = 0;
        GLint gvCoordinateHandle = 0;
        GLint gTextureHandle = 0;
        GLint gPreviousPassTextureHandle = 0;
        GLint gScreenDensityHandle = 0;
        GLint gTextureSizeHandle = 0;
    };

    Video(
        RenderingOptions renderingOptions,
        ShaderManager::Config shaderConfig,
        bool bottomLeftOrigin,
        float rotation,
        bool skipDuplicateFrames,
        bool immersiveMode,
        Rect viewportRect,
        ImmersiveMode::Config immersiveModeConfig,
        unsigned int viewportAlignment
    );
    ~Video();

    VideoLayout& getLayout() { return videoLayout; }

    void updateAspectRatio(float aspectRatio);
    void updateScreenSize(unsigned screenWidth, unsigned screenHeight);
    void updateViewportSize(Rect viewportRect, bool stretch);
    void updateViewportAlignment(unsigned int viewportAlignment);
    void updateRendererSize(unsigned width, unsigned height);
    void updateRotation(float rotation);
    void updateShaderType(ShaderManager::Config shaderConfig);

    /** Part of the frame shown on the main surface (normalized, top-left origin). */
    void updateSourceCrop(Rect crop);

    /**
     * Also draws [crop] of each frame to [window] (e.g. a second physical screen), using the
     * current GL context. Pass nullptr to stop. Must be called on the GL thread. Takes its own
     * reference to the window.
     */
    void updateSecondaryOutput(ANativeWindow* window, Rect crop);

    /** Draws each part at its own place on the main surface; empty draws the frame in one piece. */
    void updateScreenParts(const ScreenParts& parts);

    void renderFrame();

    /**
     * GLSurfaceView swaps buffers after every refresh, so one that draws nothing shows a stale or
     * blank buffer. Call this before the core runs; afterwards [drewThisRefresh] tells whether a
     * frame was drawn, by a video callback or otherwise.
     */
    void beginRefresh() { drewFrame = false; }
    bool drewThisRefresh() const { return drewFrame; }

    /** Draws the last game frame again, even when duplicate frames are skipped. */
    void redrawLastFrame();

    void onNewFrame(const void *data, unsigned width, unsigned height, size_t pitch);

    uintptr_t getCurrentFramebuffer() {
        return renderer->getFramebuffer();
    };

    bool rendersInVideoCallback() {
        return renderer->rendersInVideoCallback();
    }

private:
    void updateProgram();
    void drawOutput(VideoLayout& layout, bool drawBackground);
    void uploadPositions(const std::array<float, 12>& vertices, GLint handle);
    static void drawClipped(VideoLayout& layout);
    void renderSecondaryOutput();
    void releaseSecondaryOutput();

    float getScreenDensity(VideoLayout& layout);
    float getTextureWidth();
    float getTextureHeight();

    void initializeRenderer(RenderingOptions renderingOptions);

private:
    ShaderManager::Config requestedShaderConfig = ShaderManager::Config {
        ShaderManager::Type::SHADER_DEFAULT
    };
    std::optional<ShaderManager::Config> loadedShaderType = std::nullopt;

    bool isDirty = false;
    bool drewFrame = false;
    bool skipDuplicateFrames = false;

    std::vector<ShaderChainEntry> shadersChain;

    bool immersiveModeEnabled = false;
    ImmersiveMode immersiveMode;
    VideoLayout videoLayout;
    /** One for each screen part, stretched to its place. Empty unless parts are set. */
    std::vector<VideoLayout> partLayouts;

    VideoLayout secondaryLayout;
    ANativeWindow* secondaryWindow = nullptr;
    EGLSurface secondarySurface = EGL_NO_SURFACE;
    EGLDisplay secondaryDisplay = EGL_NO_DISPLAY;

    Renderer* renderer;

    GLuint vao = 0;
    GLuint vboPosition = 0;
    GLuint vboCoordinate = 0;
};

}

#endif //LIBRETRODROID_VIDEO_H
