/*
 *     Copyright (C) 2025  Filippo Scognamiglio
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

#ifndef LIBRETRODROID_SCREENPARTS_H
#define LIBRETRODROID_SCREENPARTS_H

#include <algorithm>
#include <utility>
#include <vector>

#include "utils/rect.h"

namespace libretrodroid {

/**
 * One screen of a dual-screen frame, drawn at its own place. [source] is a part of the frame and
 * [bounds] its place on the surface, both normalized with a top-left origin.
 */
struct ScreenPart {
    Rect source;
    Rect bounds;
};

/** Empty when the frame is drawn in one piece. */
using ScreenParts = std::vector<ScreenPart>;

inline bool sameRect(const Rect& a, const Rect& b) {
    return a.getX() == b.getX() && a.getY() == b.getY() &&
           a.getWidth() == b.getWidth() && a.getHeight() == b.getHeight();
}

inline bool sameParts(const ScreenParts& a, const ScreenParts& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const ScreenPart& x, const ScreenPart& y) {
        return sameRect(x.source, y.source) && sameRect(x.bounds, y.bounds);
    });
}

/** Position in the frame for a touch in -1..1, or -10, -10 when it is on none of the screens. */
inline std::pair<float, float> mapTouchToFrame(const ScreenParts& parts, float touchX, float touchY) {
    // A touch on the very edge can land just outside after rounding.
    constexpr float tolerance = 0.0005f;
    const float x = (touchX + 1.0f) * 0.5f;
    const float y = (touchY + 1.0f) * 0.5f;
    for (const auto& part : parts) {
        const float u = (x - part.bounds.getX()) / part.bounds.getWidth();
        const float v = (y - part.bounds.getY()) / part.bounds.getHeight();
        if (u < -tolerance || v < -tolerance || u > 1.0f + tolerance || v > 1.0f + tolerance) continue;
        return {
            part.source.getX() + part.source.getWidth() * std::clamp(u, 0.0f, 1.0f),
            part.source.getY() + part.source.getHeight() * std::clamp(v, 0.0f, 1.0f)
        };
    }
    return { -10.0f, -10.0f };
}

} // namespace libretrodroid

#endif // LIBRETRODROID_SCREENPARTS_H
