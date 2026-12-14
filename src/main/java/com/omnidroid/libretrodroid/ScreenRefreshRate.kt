package com.omnidroid.libretrodroid

import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.view.Surface
import android.view.SurfaceView

/**
 * Asks the screen to run at a multiple of the game's frame rate, so every frame stays up equally long,
 * and tells the emulator the rate the screen actually uses.
 */
class ScreenRefreshRate(
    private val view: SurfaceView,
) {
    private val displays = view.context.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager
    private var contentRate = 0f

    private val listener =
        object : DisplayManager.DisplayListener {
            override fun onDisplayAdded(displayId: Int) = Unit

            override fun onDisplayRemoved(displayId: Int) = Unit

            override fun onDisplayChanged(displayId: Int) {
                val display = view.display ?: return
                if (display.displayId == displayId) LibretroDroid.setScreenRefreshRate(display.refreshRate)
            }
        }

    fun start() {
        displays.registerDisplayListener(listener, Handler(Looper.getMainLooper()))
        view.display?.let { LibretroDroid.setScreenRefreshRate(it.refreshRate) }
    }

    fun stop() = displays.unregisterDisplayListener(listener)

    fun setContentRate(framesPerSecond: Float) {
        contentRate = framesPerSecond
        apply()
    }

    /** Call again for each new surface. */
    fun apply() {
        val surface = view.holder.surface
        if (contentRate <= 0f || surface?.isValid != true) return
        // The surface can be destroyed between the check and the call.
        runCatching {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                surface.setFrameRate(
                    contentRate,
                    Surface.FRAME_RATE_COMPATIBILITY_DEFAULT,
                    Surface.CHANGE_FRAME_RATE_ALWAYS,
                )
            } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                surface.setFrameRate(contentRate, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT)
            }
        }
    }
}
