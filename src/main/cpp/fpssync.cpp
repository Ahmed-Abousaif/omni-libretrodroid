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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include "fpssync.h"
#include "log.h"

namespace libretrodroid {

unsigned FPSSync::advanceFrames() {
    if (exactContentRate) {
        // Display callbacks jitter around their vblank. Allow a small lead so a slightly early callback can use
        // its refresh instead of repeating a picture and then demanding two core runs on the following refresh.
        const auto tolerance = isDisplayPaced() ? std::chrono::milliseconds(2) : std::chrono::milliseconds(0);
        return advanceExactFrames(std::chrono::steady_clock::now(), tolerance);
    }
    if (isDisplayPaced()) return 1;

    if (lastFrame == MIN_TIME) {
        start();
    }

    auto now = std::chrono::steady_clock::now();
    auto frames = std::max((now - lastFrame) / sampleInterval, (long long) 1);
    lastFrame = lastFrame + sampleInterval * frames;

    return static_cast<unsigned>(frames);
}

FPSSync::FPSSync(double contentRefreshRate, double screenRefreshRate, bool exactContentRate)
    : exactContentRate(exactContentRate),
      contentInterval(exactContentRate ? std::llround(1e9 / contentRefreshRate) : 0) {
    this->contentRefreshRate = contentRefreshRate;
    this->screenRefreshRate = screenRefreshRate;
    this->useVSync = std::abs(contentRefreshRate - screenRefreshRate) < FPS_TOLERANCE;
    this->sampleInterval = std::chrono::microseconds((long) ((1000000L / contentRefreshRate)));
    reset();
}

void FPSSync::start() {
    LOGI("Starting game with fps %f on a screen with refresh rate %f. Using vsync: %d", contentRefreshRate, screenRefreshRate, useVSync);
    lastFrame = std::chrono::steady_clock::now();
}

void FPSSync::reset() {
    lastFrame = MIN_TIME;
    nextContentFrame = MIN_TIME;
}

double FPSSync::getTimeStretchFactor() {
    return useVSync && !exactContentRate ? contentRefreshRate / screenRefreshRate : 1.0;
}

unsigned FPSSync::advanceExactFrames(TimePoint now, std::chrono::nanoseconds earlyTolerance) {
    // A long interruption starts a fresh clock. A short stall retains every frame of debt.
    if (nextContentFrame == MIN_TIME || now - nextContentFrame > std::chrono::milliseconds(250)) {
        nextContentFrame = now;
    }
    const auto available = now + earlyTolerance - nextContentFrame;
    if (available < std::chrono::nanoseconds::zero()) return 0;

    constexpr int64_t maxCatchUpFrames = 4;
    const auto frames = std::min<int64_t>(1 + available / contentInterval, maxCatchUpFrames);
    nextContentFrame += contentInterval * frames;
    return static_cast<unsigned>(frames);
}

void FPSSync::wait() {
    if (isDisplayPaced()) return;
    if (exactContentRate) {
        std::this_thread::sleep_until(nextContentFrame);
        return;
    }
    if (lastFrame == MIN_TIME) {
        start();
    }
    std::this_thread::sleep_until(lastFrame);
}

} //namespace libretrodroid
