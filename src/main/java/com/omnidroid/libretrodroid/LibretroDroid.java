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

package com.omnidroid.libretrodroid;

import android.view.View;

import androidx.lifecycle.Lifecycle;

import java.util.List;

public class LibretroDroid {

    public static native TextInputRequest getTextInputRequest();
    public static native boolean updateTextInput(long session, String text, boolean confirmed);

    static {
        System.loadLibrary("libretrodroid");
    }

    public static final int MOTION_SOURCE_DPAD = 0;
    public static final int MOTION_SOURCE_ANALOG_LEFT = 1;
    public static final int MOTION_SOURCE_ANALOG_RIGHT = 2;
    public static final int MOTION_SOURCE_POINTER = 3;

    public static final int SHADER_DEFAULT = 0;
    public static final int SHADER_CRT = 1;
    public static final int SHADER_LCD = 2;
    public static final int SHADER_SHARP = 3;
    public static final int SHADER_UPSCALE_CUT = 4;
    public static final int SHADER_UPSCALE_CUT2 = 5;
    public static final int SHADER_UPSCALE_CUT3 = 6;

    public static final String SHADER_UPSCALE_CUT_PARAM_USE_DYNAMIC_BLEND = "USE_DYNAMIC_BLEND";
    public static final String SHADER_UPSCALE_CUT_PARAM_BLEND_MIN_CONTRAST_EDGE = "BLEND_MIN_CONTRAST_EDGE";
    public static final String SHADER_UPSCALE_CUT_PARAM_BLEND_MAX_CONTRAST_EDGE = "BLEND_MAX_CONTRAST_EDGE";
    public static final String SHADER_UPSCALE_CUT_PARAM_BLEND_MIN_SHARPNESS = "BLEND_MIN_SHARPNESS";
    public static final String SHADER_UPSCALE_CUT_PARAM_BLEND_MAX_SHARPNESS = "BLEND_MAX_SHARPNESS";
    public static final String SHADER_UPSCALE_CUT_PARAM_STATIC_BLEND_SHARPNESS = "STATIC_BLEND_SHARPNESS";
    public static final String SHADER_UPSCALE_CUT_PARAM_EDGE_USE_FAST_LUMA = "EDGE_USE_FAST_LUMA";
    public static final String SHADER_UPSCALE_CUT_PARAM_EDGE_MIN_VALUE = "EDGE_MIN_VALUE";
    public static final String SHADER_UPSCALE_CUT_PARAM_EDGE_MIN_CONTRAST = "EDGE_MIN_CONTRAST";

    public static final String SHADER_UPSCALE_CUT2_PARAM_USE_DYNAMIC_BLEND = "USE_DYNAMIC_BLEND";
    public static final String SHADER_UPSCALE_CUT2_PARAM_BLEND_MIN_CONTRAST_EDGE = "BLEND_MIN_CONTRAST_EDGE";
    public static final String SHADER_UPSCALE_CUT2_PARAM_BLEND_MAX_CONTRAST_EDGE = "BLEND_MAX_CONTRAST_EDGE";
    public static final String SHADER_UPSCALE_CUT2_PARAM_BLEND_MIN_SHARPNESS = "BLEND_MIN_SHARPNESS";
    public static final String SHADER_UPSCALE_CUT2_PARAM_BLEND_MAX_SHARPNESS = "BLEND_MAX_SHARPNESS";
    public static final String SHADER_UPSCALE_CUT2_PARAM_STATIC_BLEND_SHARPNESS = "STATIC_BLEND_SHARPNESS";
    public static final String SHADER_UPSCALE_CUT2_PARAM_EDGE_USE_FAST_LUMA = "EDGE_USE_FAST_LUMA";
    public static final String SHADER_UPSCALE_CUT2_PARAM_SOFT_EDGES_SHARPENING = "SOFT_EDGES_SHARPENING";
    public static final String SHADER_UPSCALE_CUT2_PARAM_SOFT_EDGES_SHARPENING_AMOUNT = "SOFT_EDGES_SHARPENING_AMOUNT";
    public static final String SHADER_UPSCALE_CUT2_PARAM_HARD_EDGES_SEARCH_MAX_ERROR = "HARD_EDGES_SEARCH_MAX_ERROR";

    public static final String SHADER_UPSCALE_CUT3_PARAM_USE_DYNAMIC_BLEND = "USE_DYNAMIC_BLEND";
    public static final String SHADER_UPSCALE_CUT3_PARAM_BLEND_MIN_CONTRAST_EDGE = "BLEND_MIN_CONTRAST_EDGE";
    public static final String SHADER_UPSCALE_CUT3_PARAM_BLEND_MAX_CONTRAST_EDGE = "BLEND_MAX_CONTRAST_EDGE";
    public static final String SHADER_UPSCALE_CUT3_PARAM_BLEND_MIN_SHARPNESS = "BLEND_MIN_SHARPNESS";
    public static final String SHADER_UPSCALE_CUT3_PARAM_BLEND_MAX_SHARPNESS = "BLEND_MAX_SHARPNESS";
    public static final String SHADER_UPSCALE_CUT3_PARAM_STATIC_BLEND_SHARPNESS = "STATIC_BLEND_SHARPNESS";
    public static final String SHADER_UPSCALE_CUT3_PARAM_EDGE_USE_FAST_LUMA = "EDGE_USE_FAST_LUMA";
    public static final String SHADER_UPSCALE_CUT3_PARAM_SOFT_EDGES_SHARPENING = "SOFT_EDGES_SHARPENING";
    public static final String SHADER_UPSCALE_CUT3_PARAM_SOFT_EDGES_SHARPENING_AMOUNT = "SOFT_EDGES_SHARPENING_AMOUNT";
    public static final String SHADER_UPSCALE_CUT3_PARAM_HARD_EDGES_SEARCH_MAX_ERROR = "HARD_EDGES_SEARCH_MAX_ERROR";
    public static final String SHADER_UPSCALE_CUT3_PARAM_HARD_EDGES_SEARCH_MAX_DISTANCE = "HARD_EDGES_SEARCH_MAX_DISTANCE";

    public static final int GLES_VERSION_2 = 2;
    public static final int GLES_VERSION_3 = 3;
    public static final int GLES_VERSION_VULKAN = 5;

    public static final int ERROR_LOAD_LIBRARY = 0;
    public static final int ERROR_LOAD_GAME = 1;
    public static final int ERROR_GL_NOT_COMPATIBLE = 2;
    public static final int ERROR_SERIALIZATION = 3;
    public static final int ERROR_CHEAT = 4;
    public static final int ERROR_VULKAN_UNAVAILABLE = 5;
    public static final int ERROR_GENERIC = -1;

    public static native void create(
        int GLESVersion,
        String coreFilePath,
        String systemDir,
        String savesDir,
        Variable[] variables,
        GLRetroShader shaderConfig,
        float refreshRate,
        boolean preferLowLatencyAudio,
        boolean enableVirtualFileSystem,
        boolean enableMicrophone,
        boolean skipDuplicateFrames,
        boolean allowFrameCatchUp,
        ImmersiveMode immersiveMode,
        String language
    );

    public static native void loadGameFromPath(String gameFilePath);
    public static native void loadGameFromBytes(byte[] gameFileBytes);
    public static native void loadGameFromVirtualFiles(List<DetachedVirtualFile> virtualFiles);
    public static native void resume();

    public static native void setSurface(android.view.Surface surface);
    public static native void onSurfaceCreated();
    public static native void onSurfaceChanged(int width, int height);
    public static native void onSurfaceDestroyed();

    public static native void pause();
    public static native void destroy();

    public static native void step(RetroViewListener listener);

    /** The rate the screen refreshes at, which can change while a game runs. */
    public static native void setScreenRefreshRate(float refreshRate);

    public static native void reset();

    public static native void setRumbleEnabled(boolean enabled);
    public static native void setNonBlockingVulkanPresent(boolean enabled);
    public static native void setAsyncVulkanPresentation(boolean enabled);
    public static native boolean isAsyncVulkanPresentation();
    public static native void setFrameSpeed(float speed);
    public static native void setAudioEnabled(boolean enabled);
    public static native void setShaderConfig(GLRetroShader shader);
    public static native void setCacheDirectory(String cacheDir);
    public static native void setViewport(float x, float y, float width, float height);
    public static native float[] setPresentationViewport(float x, float y, float width, float height, boolean stretch);
    public static native void setViewportAlignment(int viewportAlignment);

    /**
     * Dual-screen split. The main surface shows the primary crop of each frame; when
     * {@code secondarySurface} is not null it also shows the secondary crop. Crops are
     * normalized to the frame with a top-left origin; pass 0, 0, 1, 1 for the whole frame.
     */
    public static native void setDualScreenOutputs(
        float primaryX, float primaryY, float primaryWidth, float primaryHeight,
        android.view.Surface secondarySurface,
        float secondaryX, float secondaryY, float secondaryWidth, float secondaryHeight
    );

    /**
     * Draws parts of the frame at their own places on the main surface, such as the two screens of
     * a DS. Each part is eight numbers: the x, y, width and height of its source in the frame, then
     * of its place on the surface, normalized with a top-left origin. An empty array draws the
     * frame in one piece. Has no effect while {@link #setDualScreenOutputs} splits the frame. Call
     * it on the emulation thread.
     */
    public static native void setScreenParts(float[] parts);

    /** Touch on the secondary surface, normalized to its picture. Values outside 0..1 release. */
    public static native void onSecondaryTouchEvent(float x, float y);

    public static native byte[] serializeState();
    public static native boolean unserializeState(byte[] state);

    public static native void setCheat(int index, boolean enable, String code);
    public static native void resetCheat();

    public static native byte[] serializeSRAM();
    public static native boolean unserializeSRAM(byte[] sram);

    public static native void updateVariable(Variable variable);
    public static native Variable[] getVariables();

    public static native int availableDisks();
    public static native int currentDisk();
    public static native void changeDisk(int index);

    public static native void onMotionEvent(int port, int motionSource, float xAxis, float yAxis);
    public static native void onTouchEvent(float xAxis, float yAxis);

    public static void enableMotionSensors(View view, Lifecycle lifecycle) {
        AndroidMotionSensors.bind(view, lifecycle);
    }

    /** Tilt reads the right stick only when the device has no accelerometer. */
    public static final int MOTION_STICK_AUTO = 0;
    /** Tilt always reads the right stick of port 0. */
    public static final int MOTION_STICK_ALWAYS = 1;
    /** Tilt never reads the right stick. */
    public static final int MOTION_STICK_OFF = 2;

    /**
     * Chooses where accelerometer readings come from while motion sensors are enabled.
     * Applies to the current game and later ones until changed.
     */
    public static void setMotionStickMode(int mode) {
        AndroidMotionSensors.setStickMode(mode);
    }

    /** True while the accelerometer reported to the core comes from the right stick. */
    public static boolean isMotionStickActive() {
        return AndroidMotionSensors.isStickActive();
    }

    /**
     * Treats the device's current pose as level for accelerometer readings, until the screen
     * rotates or the game ends. Returns false when no accelerometer is being read.
     */
    public static boolean recenterMotionSensors() {
        return AndroidMotionSensors.recenterCurrent();
    }

    static native void setMotionStickFallback(boolean enabled);

    static native void setMotionSensorProvider(AndroidMotionSensors provider);

    public static native void onKeyboardEvent(boolean down, int key, int character, int modifiers);

    public static native void onKeyEvent(int port, int action, int keyCode);

    public static native void refreshAspectRatio();

    public static native Controller[][] getControllers();
    public static native void setControllerType(int port, int type);

    public static native void setProfilingEnabled(boolean enabled);
    public static native boolean isProfilingEnabled();
    public static native double[] getProfilingStats();

    public static native void onTrimMemory(int level);

    public static native void registerWorkerThread(int threadId);
    public static native void unregisterWorkerThread(int threadId);
}

