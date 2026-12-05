// SPDX-License-Identifier: GPL-3.0-or-later
#include "streamresampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace libretrodroid {

#if defined(__ARM_NEON)
namespace {
float sumLanes(float32x4_t values) {
#if defined(__aarch64__)
    return vaddvq_f32(values);
#else
    const auto pairs = vadd_f32(vget_low_f32(values), vget_high_f32(values));
    return vget_lane_f32(pairs, 0) + vget_lane_f32(pairs, 1);
#endif
}
} // namespace
#endif

void StreamResampler::configure(double inputPerOutput, int maxInputFrames) {
    constexpr double pi = 3.14159265358979323846;
    const double cutoff = 0.94 / std::max(1.0, inputPerOutput);
    coefficients.resize(phases * taps);
    samples.resize((history + maxInputFrames) * 2);

    for (int phase = 0; phase < phases; ++phase) {
        const double fraction = static_cast<double>(phase) / phases;
        float* row = coefficients.data() + phase * taps;
        double sum = 0.0;
        for (int tap = 0; tap < taps; ++tap) {
            const double distance = tap - taps / 2 + 1 - fraction;
            const double x = pi * cutoff * distance;
            const double angle = 2.0 * pi * (distance / taps + 0.5);
            const double window = 0.35875 - 0.48829 * std::cos(angle)
                                  + 0.14128 * std::cos(2.0 * angle) - 0.01168 * std::cos(3.0 * angle);
            row[tap] = static_cast<float>(cutoff * window * (std::abs(x) < 1e-9 ? 1.0 : std::sin(x) / x));
            sum += row[tap];
        }
        for (int tap = 0; tap < taps; ++tap) {
            row[tap] = static_cast<float>(row[tap] / sum);
        }
    }
    reset();
}

void StreamResampler::reset() {
    std::fill_n(samples.data(), history * 2, 0.0f);
    position = history - delay;
}

void StreamResampler::process(
    const int16_t* input, int inputFrames, int16_t* output, int outputFrames, double step
) {
    if (outputFrames <= 0) return;

    std::copy_n(input, inputFrames * 2, samples.data() + history * 2);
    const int total = history + inputFrames;
    const double target = total - delay;
    if (step <= 0.0 || std::abs(position + outputFrames * step - target) > 3.0) {
        step = std::max(0.0, (target - position) / outputFrames);
    }
    // Quantize the cursor and increment once per burst. The double cursor below carries the
    // exact advance between bursts, so changing the device callback size cannot accumulate drift.
    constexpr int extraBits = 24;
    constexpr int64_t units = int64_t{1} << (phaseBits + extraBits);
    constexpr int64_t halfPhase = int64_t{1} << (extraBits - 1);
    auto cursor = std::llround(position * units) + halfPhase;
    const auto increment = std::llround(step * units);
    const int firstPhase = (taps / 2 - 1) * phases;
    const int lastPhase = (total - taps / 2 - 1) * phases;
    for (int frame = 0; frame < outputFrames; ++frame, cursor += increment) {
        const int center = std::clamp(static_cast<int>(cursor >> extraBits), firstPhase, lastPhase);
        const int base = center >> phaseBits;
        const int phase = center & (phases - 1);
        const float* row = coefficients.data() + phase * taps;
        const float* source = samples.data() + (base - taps / 2 + 1) * 2;
#if defined(__ARM_NEON)
        auto leftSum = vdupq_n_f32(0.0f);
        auto rightSum = vdupq_n_f32(0.0f);
        for (int tap = 0; tap < taps; tap += 4) {
            const auto stereo = vld2q_f32(source + tap * 2);
            const auto weights = vld1q_f32(row + tap);
            leftSum = vmlaq_f32(leftSum, stereo.val[0], weights);
            rightSum = vmlaq_f32(rightSum, stereo.val[1], weights);
        }
        const float left = sumLanes(leftSum);
        const float right = sumLanes(rightSum);
#else
        float left = 0.0f, right = 0.0f;
        for (int tap = 0; tap < taps; ++tap) {
            left += source[tap * 2] * row[tap];
            right += source[tap * 2 + 1] * row[tap];
        }
#endif
        output[frame * 2] = static_cast<int16_t>(std::clamp(left, -32768.0f, 32767.0f));
        output[frame * 2 + 1] = static_cast<int16_t>(std::clamp(right, -32768.0f, 32767.0f));
    }
    position += outputFrames * step - inputFrames;
    std::memmove(samples.data(), samples.data() + inputFrames * 2, history * 2 * sizeof(float));
}

} // namespace libretrodroid
