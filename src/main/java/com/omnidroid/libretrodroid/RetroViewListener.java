package com.omnidroid.libretrodroid;

/** What a core reports while it runs. Called on the emulation thread, after the frame that caused it. */
public interface RetroViewListener {
    void refreshAspectRatio();

    void sendRumbleEvent(int port, float strengthWeak, float strengthStrong);

    /** @param message UTF-8 text the core wants the player to see. */
    void showCoreMessage(byte[] message, int durationMillis);

    /** The frame rate of the game, when it starts and whenever it changes. */
    void onContentFrameRate(float framesPerSecond);
}
