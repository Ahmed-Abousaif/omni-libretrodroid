// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <vector>

namespace libretrodroid {

class StreamResampler {
public:
    void configure(double inputPerOutput, int maxInputFrames);
    void reset();
    // A step of zero fits a short read over the output while preserving sample history.
    void process(const int16_t* input, int inputFrames, int16_t* output, int outputFrames, double step);

private:
    static constexpr int taps = 40;
    static constexpr int phaseBits = 8;
    static constexpr int phases = 1 << phaseBits;
    static constexpr int history = taps + 8;
    static constexpr int delay = taps / 2 + 4;
    double position = history - delay;
    std::vector<float> coefficients;
    std::vector<float> samples;
};

} // namespace libretrodroid
