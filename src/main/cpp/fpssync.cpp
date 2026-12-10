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
    if (exactContentRate) return advanceExactFrames(std::chrono::steady_clock::now());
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
    // A screen within tolerance of the content rate drives the core once per refresh, with audio stretched to
    // match (see getTimeStretchFactor). Running the core on its own clock against such a screen would repeat a
    // picture every few seconds (every ~3.7 s for 59.73 Hz content on 60 Hz) and jitter between 0 and 2 core
    // runs per refresh whenever the two clocks are in phase. Exact pacing is only for screens that do not match.
    : exactContentRate(exactContentRate && std::abs(contentRefreshRate - screenRefreshRate) >= FPS_TOLERANCE),
      contentInterval(std::llround(1e9 / contentRefreshRate)) {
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

double FPSSync::getTimeStretchFactor() const {
    // Display pacing runs the core once per refresh, so it makes screenRefreshRate frames of audio every second
    // instead of contentRefreshRate: audio arrives faster by screen / content and must be consumed that much faster.
    // On its own clock (exact pacing, or software pacing under Vulkan MAILBOX) it arrives at the core's own rate.
    return isDisplayPaced() && !exactContentRate ? screenRefreshRate / contentRefreshRate : 1.0;
}

unsigned FPSSync::advanceExactFrames(TimePoint now, std::chrono::nanoseconds earlyTolerance) {
    // A long interruption starts a fresh clock.
    if (nextContentFrame == MIN_TIME || now - nextContentFrame > std::chrono::milliseconds(250)) {
        nextContentFrame = now;
    }
    const auto available = now + earlyTolerance - nextContentFrame;
    if (available < std::chrono::nanoseconds::zero()) return 0;

    // Run at most maxCatchUpFrames and drop any further debt. Carrying debt forward makes a device that is
    // already too slow run even more core frames per refresh, which falls further behind until the reset above.
    // Skipping the dropped slots keeps the clock in phase with the original deadlines.
    const int64_t due = 1 + available / contentInterval;
    const int64_t frames = std::min<int64_t>(due, maxCatchUpFrames);
    nextContentFrame += contentInterval * due;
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
