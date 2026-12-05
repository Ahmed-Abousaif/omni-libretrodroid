/*
 *     Copyright (C) 2020  Filippo Scognamiglio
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
#include <cstring>
#include "linearresampler.h"

namespace libretrodroid {

void LinearResampler::resample(const int16_t *source, int32_t inputFrames, int16_t *sink, int32_t sinkFrames) {
    if (sinkFrames <= 0) return;
    if (inputFrames <= 0) {
        std::fill_n(sink, 2 * sinkFrames, int16_t{0});
        return;
    }
    if (inputFrames == sinkFrames) {
        std::memcpy(sink, source, 2 * sinkFrames * sizeof(int16_t));
        return;
    }

    const double step = static_cast<double>(inputFrames) / sinkFrames;
    for (int32_t frame = 0; frame < sinkFrames; ++frame) {
        const double position = frame * step;
        const auto base = static_cast<int32_t>(position);
        const auto next = std::min(base + 1, inputFrames - 1);
        const double fraction = position - base;
        for (int channel = 0; channel < 2; ++channel) {
            const auto current = source[base * 2 + channel];
            const auto difference = source[next * 2 + channel] - current;
            sink[frame * 2 + channel] = static_cast<int16_t>(current + difference * fraction);
        }
    }
}

} //namespace libretrodroid
