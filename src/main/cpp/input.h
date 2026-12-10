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

#ifndef LIBRETRODROID_INPUT_H
#define LIBRETRODROID_INPUT_H

#include <cstdint>
#include <mutex>
#include <array>
#include <atomic>
#include <vector>
#include "../../libretro-common/include/libretro.h"

namespace libretrodroid {

class Input {

private:
    // Written on the UI thread under padsMutex, then published to the atomics below.
    struct GamePadState {
        uint32_t pressed = 0;   // Bits 0-15: RETRO_DEVICE_ID_JOYPAD_*; bits 16-19: the four diagonals.
        int dpadXAxis = 0;
        int dpadYAxis = 0;
        float joypadLeftXAxis = 0;
        float joypadLeftYAxis = 0;
        float joypadRightXAxis = 0;
        float joypadRightYAxis = 0;
        float pointerScreenXAxis = -1;
        float pointerScreenYAxis = -1;
    };

    // What the core reads. Cores query input_state many times per frame, sometimes from their
    // own threads, so reads are lock-free loads of values already resolved on the writer side.
    struct PublishedPad {
        std::atomic<uint32_t> buttons { 0 };  // Bits 0-15 resolved (d-pad merged); bits 16-19 raw diagonals.
        std::atomic<uint64_t> analog { 0 };   // Four int16: left X, left Y, right X, right Y.
        std::atomic<uint64_t> pointer { 0 };  // int16 X, int16 Y, pressed flag.
    };

public:
    static constexpr int MOTION_SOURCE_DPAD = 0;
    static constexpr int MOTION_SOURCE_ANALOG_LEFT = 1;
    static constexpr int MOTION_SOURCE_ANALOG_RIGHT = 2;
    static constexpr int MOTION_SOURCE_POINTER = 3;
    static constexpr int MAX_RANGE_MOTION = 0x7fff;

    static constexpr int RETRO_DEVICE_ID_JOYPAD_UP_LEFT = 50;
    static constexpr int RETRO_DEVICE_ID_JOYPAD_UP_RIGHT = 51;
    static constexpr int RETRO_DEVICE_ID_JOYPAD_DOWN_LEFT = 52;
    static constexpr int RETRO_DEVICE_ID_JOYPAD_DOWN_RIGHT = 53;

    int16_t getInputState(unsigned port, unsigned device, unsigned index, unsigned id);

    struct KeyboardEvent { bool down; unsigned key; uint32_t character; uint16_t modifiers; };
    void onKeyboardEvent(bool down, unsigned key, uint32_t character, uint16_t modifiers);
    std::vector<KeyboardEvent> takeKeyboardEvents();
    void onKeyEvent(unsigned int port, int action, int keyCode);
    void onMotionEvent(int port, int motionSource, float xAxis, float yAxis);
    /** Releases every button, centres every axis and drops queued keyboard events. */
    void reset();

private:
    const int UNKNOWN_KEY = -1;

    int convertAndroidToLibretroKey(int keyCode) const;
    void publish(unsigned port);   // Requires padsMutex.

    static constexpr size_t KEYBOARD_WORDS = (RETROK_LAST + 63) / 64;

    mutable std::mutex padsMutex;
    GamePadState pads[4];
    std::vector<KeyboardEvent> keyboardEvents;

    PublishedPad published[4];
    std::atomic<uint64_t> keyboardKeys[KEYBOARD_WORDS] {};
    std::atomic<bool> hasKeyboardEvents { false };
};

}

#endif //LIBRETRODROID_INPUT_H
