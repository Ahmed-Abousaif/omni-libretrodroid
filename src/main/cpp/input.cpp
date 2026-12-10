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

#include "input.h"

#include <algorithm>
#include <cmath>

#include <android/input.h>
#include <android/keycodes.h>

#include "../../libretro-common/include/libretro.h"

namespace libretrodroid {

namespace {

constexpr uint32_t bit(unsigned id) {
    // Diagonals (50-53) live above the 16 standard buttons.
    return id < 16 ? (1u << id) : (1u << (16 + id - Input::RETRO_DEVICE_ID_JOYPAD_UP_LEFT));
}

int16_t toAxis(double value) {
    const double scaled = value * Input::MAX_RANGE_MOTION;
    return static_cast<int16_t>(std::clamp(scaled, -32768.0, 32767.0));
}

uint64_t pack(int16_t a, int16_t b, int16_t c, int16_t d) {
    return static_cast<uint64_t>(static_cast<uint16_t>(a))
        | static_cast<uint64_t>(static_cast<uint16_t>(b)) << 16
        | static_cast<uint64_t>(static_cast<uint16_t>(c)) << 32
        | static_cast<uint64_t>(static_cast<uint16_t>(d)) << 48;
}

int16_t unpack(uint64_t packed, unsigned slot) {
    return static_cast<int16_t>(static_cast<uint16_t>(packed >> (16 * slot)));
}

} // namespace

int16_t Input::getInputState(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port >= 4) return 0;
    const PublishedPad& pad = published[port];

    switch (device & RETRO_DEVICE_MASK) {
        case RETRO_DEVICE_KEYBOARD:
            if (id >= RETROK_LAST) return 0;
            return (keyboardKeys[id / 64].load(std::memory_order_relaxed) >> (id % 64)) & 1u;

        case RETRO_DEVICE_JOYPAD: {
            const uint32_t buttons = pad.buttons.load(std::memory_order_relaxed);
            if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return static_cast<int16_t>(buttons & 0xFFFFu);
            if (id < 16 || (id >= RETRO_DEVICE_ID_JOYPAD_UP_LEFT && id <= RETRO_DEVICE_ID_JOYPAD_DOWN_RIGHT)) {
                return (buttons & bit(id)) != 0;
            }
            return 0;
        }

        case RETRO_DEVICE_ANALOG: {
            if (index == RETRO_DEVICE_INDEX_ANALOG_BUTTON) {
                if (id >= 16) return 0;
                return (pad.buttons.load(std::memory_order_relaxed) & bit(id)) ? MAX_RANGE_MOTION : 0;
            }
            if (index > RETRO_DEVICE_INDEX_ANALOG_RIGHT || id > RETRO_DEVICE_ID_ANALOG_Y) return 0;
            return unpack(pad.analog.load(std::memory_order_relaxed), index * 2 + id);
        }

        case RETRO_DEVICE_POINTER: {
            // TODO... Here we should handle multitouch...
            if (index > 0) return 0;
            const uint64_t pointer = pad.pointer.load(std::memory_order_relaxed);
            switch (id) {
                case RETRO_DEVICE_ID_POINTER_PRESSED: return unpack(pointer, 2);
                case RETRO_DEVICE_ID_POINTER_X: return unpack(pointer, 0);
                case RETRO_DEVICE_ID_POINTER_Y: return unpack(pointer, 1);
                default: return 0;
            }
        }

        default:
            return 0;
    }
}

void Input::publish(unsigned port) {
    const GamePadState& pad = pads[port];
    uint32_t buttons = pad.pressed;
    const auto anyOf = [&](unsigned a, unsigned b, unsigned c) {
        return (pad.pressed & (bit(a) | bit(b) | bit(c))) != 0;
    };
    const bool left = pad.dpadXAxis == -1 || anyOf(RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_DOWN_LEFT, RETRO_DEVICE_ID_JOYPAD_UP_LEFT);
    const bool right = pad.dpadXAxis == 1 || anyOf(RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_UP_RIGHT, RETRO_DEVICE_ID_JOYPAD_DOWN_RIGHT);
    const bool up = pad.dpadYAxis == -1 || anyOf(RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_UP_LEFT, RETRO_DEVICE_ID_JOYPAD_UP_RIGHT);
    const bool down = pad.dpadYAxis == 1 || anyOf(RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_DOWN_LEFT, RETRO_DEVICE_ID_JOYPAD_DOWN_RIGHT);
    buttons &= ~(bit(RETRO_DEVICE_ID_JOYPAD_LEFT) | bit(RETRO_DEVICE_ID_JOYPAD_RIGHT) |
                 bit(RETRO_DEVICE_ID_JOYPAD_UP) | bit(RETRO_DEVICE_ID_JOYPAD_DOWN));
    if (left) buttons |= bit(RETRO_DEVICE_ID_JOYPAD_LEFT);
    if (right) buttons |= bit(RETRO_DEVICE_ID_JOYPAD_RIGHT);
    if (up) buttons |= bit(RETRO_DEVICE_ID_JOYPAD_UP);
    if (down) buttons |= bit(RETRO_DEVICE_ID_JOYPAD_DOWN);

    const bool pointerActive = pad.pointerScreenXAxis >= 0 && pad.pointerScreenYAxis >= 0;
    PublishedPad& out = published[port];
    out.buttons.store(buttons, std::memory_order_relaxed);
    out.analog.store(pack(toAxis(pad.joypadLeftXAxis), toAxis(pad.joypadLeftYAxis),
                          toAxis(pad.joypadRightXAxis), toAxis(pad.joypadRightYAxis)),
                     std::memory_order_relaxed);
    out.pointer.store(pack(toAxis(2.0 * (pad.pointerScreenXAxis - 0.5)),
                           toAxis(2.0 * (pad.pointerScreenYAxis - 0.5)),
                           pointerActive ? 1 : 0, 0),
                      std::memory_order_relaxed);
}

int Input::convertAndroidToLibretroKey(int keyCode) const {
    switch (keyCode) {
        case AKEYCODE_BUTTON_START:
            return RETRO_DEVICE_ID_JOYPAD_START;
        case AKEYCODE_BUTTON_SELECT:
            return RETRO_DEVICE_ID_JOYPAD_SELECT;
        case AKEYCODE_BUTTON_A:
            return RETRO_DEVICE_ID_JOYPAD_A;
        case AKEYCODE_BUTTON_X:
            return RETRO_DEVICE_ID_JOYPAD_X;
        case AKEYCODE_BUTTON_Y:
            return RETRO_DEVICE_ID_JOYPAD_Y;
        case AKEYCODE_BUTTON_B:
            return RETRO_DEVICE_ID_JOYPAD_B;
        case AKEYCODE_BUTTON_C:
            return RETRO_DEVICE_ID_JOYPAD_X;
        case AKEYCODE_BUTTON_Z:
            return RETRO_DEVICE_ID_JOYPAD_Y;
        case AKEYCODE_BUTTON_1:
            return RETRO_DEVICE_ID_JOYPAD_START;
        case AKEYCODE_BUTTON_2:
            return RETRO_DEVICE_ID_JOYPAD_SELECT;
        case AKEYCODE_BUTTON_L1:
            return RETRO_DEVICE_ID_JOYPAD_L;
        case AKEYCODE_BUTTON_L2:
            return RETRO_DEVICE_ID_JOYPAD_L2;
        case AKEYCODE_BUTTON_R1:
            return RETRO_DEVICE_ID_JOYPAD_R;
        case AKEYCODE_BUTTON_R2:
            return RETRO_DEVICE_ID_JOYPAD_R2;
        case AKEYCODE_BUTTON_THUMBL:
            return RETRO_DEVICE_ID_JOYPAD_L3;
        case AKEYCODE_BUTTON_THUMBR:
            return RETRO_DEVICE_ID_JOYPAD_R3;
        case AKEYCODE_DPAD_UP:
            return RETRO_DEVICE_ID_JOYPAD_UP;
        case AKEYCODE_DPAD_DOWN:
            return RETRO_DEVICE_ID_JOYPAD_DOWN;
        case AKEYCODE_DPAD_LEFT:
            return RETRO_DEVICE_ID_JOYPAD_LEFT;
        case AKEYCODE_DPAD_RIGHT:
            return RETRO_DEVICE_ID_JOYPAD_RIGHT;
        case AKEYCODE_DPAD_UP_RIGHT:
            return Input::RETRO_DEVICE_ID_JOYPAD_UP_RIGHT;
        case AKEYCODE_DPAD_UP_LEFT:
            return Input::RETRO_DEVICE_ID_JOYPAD_UP_LEFT;
        case AKEYCODE_DPAD_DOWN_RIGHT:
            return Input::RETRO_DEVICE_ID_JOYPAD_DOWN_RIGHT;
        case AKEYCODE_DPAD_DOWN_LEFT:
            return Input::RETRO_DEVICE_ID_JOYPAD_DOWN_LEFT;
        default:
            return UNKNOWN_KEY;
    }
}

void Input::onKeyboardEvent(bool down, unsigned key, uint32_t character, uint16_t modifiers) {
    if (key == RETROK_UNKNOWN || key >= RETROK_LAST) return;
    std::lock_guard<std::mutex> lock(padsMutex);
    const uint64_t mask = uint64_t { 1 } << (key % 64);
    if (down) {
        keyboardKeys[key / 64].fetch_or(mask, std::memory_order_relaxed);
    } else {
        keyboardKeys[key / 64].fetch_and(~mask, std::memory_order_relaxed);
    }
    keyboardEvents.push_back({down, key, character, modifiers});
    hasKeyboardEvents.store(true, std::memory_order_release);
}

std::vector<Input::KeyboardEvent> Input::takeKeyboardEvents() {
    // Called before every core run; skip the lock in the common case of no keyboard.
    if (!hasKeyboardEvents.load(std::memory_order_acquire)) return {};
    std::lock_guard<std::mutex> lock(padsMutex);
    std::vector<KeyboardEvent> events;
    events.swap(keyboardEvents);
    hasKeyboardEvents.store(false, std::memory_order_relaxed);
    return events;
}

void Input::onKeyEvent(unsigned int port, int action, int keyCode) {
    int retroKeyCode = convertAndroidToLibretroKey(keyCode);
    if (retroKeyCode == UNKNOWN_KEY) {
        return;
    }
    if (port >= 4) {
        return;
    }

    std::lock_guard<std::mutex> lock(padsMutex);
    if (action == AKEY_EVENT_ACTION_DOWN) {
        pads[port].pressed |= bit(retroKeyCode);
    } else if (action == AKEY_EVENT_ACTION_UP) {
        pads[port].pressed &= ~bit(retroKeyCode);
    } else {
        return;
    }
    publish(port);
}

void Input::onMotionEvent(int port, int motionSource, float xAxis, float yAxis) {
    if (port < 0 || port >= 4) {
        return;
    }

    std::lock_guard<std::mutex> lock(padsMutex);
    switch (motionSource) {
        case Input::MOTION_SOURCE_DPAD:
            pads[port].dpadXAxis = (int) round(xAxis);
            pads[port].dpadYAxis = (int) round(yAxis);
            break;

        case Input::MOTION_SOURCE_ANALOG_LEFT:
            pads[port].joypadLeftXAxis = xAxis;
            pads[port].joypadLeftYAxis = yAxis;
            break;

        case Input::MOTION_SOURCE_ANALOG_RIGHT:
            pads[port].joypadRightXAxis = xAxis;
            pads[port].joypadRightYAxis = yAxis;
            break;

        case Input::MOTION_SOURCE_POINTER:
            pads[port].pointerScreenXAxis = xAxis;
            pads[port].pointerScreenYAxis = yAxis;
            break;

        default:
            return;
    }
    publish(port);
}

void Input::reset() {
    std::lock_guard<std::mutex> lock(padsMutex);
    for (unsigned port = 0; port < 4; ++port) {
        pads[port] = GamePadState();
        publish(port);
    }
    for (auto& word : keyboardKeys) word.store(0, std::memory_order_relaxed);
    keyboardEvents.clear();
    hasKeyboardEvents.store(false, std::memory_order_relaxed);
}

} //namespace libretrodroid
