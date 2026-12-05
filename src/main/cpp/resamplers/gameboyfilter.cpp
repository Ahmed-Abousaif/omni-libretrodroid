// SPDX-License-Identifier: GPL-3.0-or-later
#include "gameboyfilter.h"

#include <algorithm>
#include <cmath>

namespace libretrodroid {

void GameBoyFilter::Biquad::set(double num0, double num1, double num2, double den0, double den1, double den2) {
    b0 = num0 / den0;
    b1 = num1 / den0;
    b2 = num2 / den0;
    a1 = den1 / den0;
    a2 = den2 / den0;
}

void GameBoyFilter::Biquad::process(std::array<double, 2>& samples) {
    for (size_t channel = 0; channel < samples.size(); ++channel) {
        const double sample = samples[channel];
        const double output = b0 * sample + state1[channel];
        state1[channel] = b1 * sample - a1 * output + state2[channel];
        state2[channel] = b2 * sample - a2 * output;
        samples[channel] = output;
    }
}

void GameBoyFilter::configure(double sampleRate) {
    constexpr double pi = 3.14159265358979323846;
    const double radiansPerHz = 2.0 * pi / sampleRate;
    charge = std::exp(-radiansPerHz * 175.0);

    // Shape the low end after removing the DC component.
    const double highPass = radiansPerHz * 245.0;
    const double highPassCos = std::cos(highPass);
    const double highPassAlpha = std::sin(highPass) / std::sqrt(2.0);
    tone[0].set((1.0 + highPassCos) / 2.0, -(1.0 + highPassCos), (1.0 + highPassCos) / 2.0,
                1.0 + highPassAlpha, -2.0 * highPassCos, 1.0 - highPassAlpha);

    const double dip = radiansPerHz * 185.0;
    const double dipGain = std::pow(10.0, -24.0 / 40.0);
    const double dipAlpha = std::sin(dip) / 4.0;
    tone[1].set(1.0 + dipAlpha * dipGain, -2.0 * std::cos(dip), 1.0 - dipAlpha * dipGain,
                1.0 + dipAlpha / dipGain, -2.0 * std::cos(dip), 1.0 - dipAlpha / dipGain);

    const double shelf = radiansPerHz * 1000.0;
    const double shelfGain = std::pow(10.0, -4.25 / 40.0);
    const double shelfCos = std::cos(shelf);
    const double shelfSlope = std::sqrt(2.0 * shelfGain) * std::sin(shelf);
    const double shelfPlus = shelfGain + 1.0;
    const double shelfMinus = shelfGain - 1.0;
    tone[2].set(shelfGain * (shelfPlus + shelfMinus * shelfCos + shelfSlope),
                -2.0 * shelfGain * (shelfMinus + shelfPlus * shelfCos),
                shelfGain * (shelfPlus + shelfMinus * shelfCos - shelfSlope),
                shelfPlus - shelfMinus * shelfCos + shelfSlope,
                2.0 * (shelfMinus - shelfPlus * shelfCos),
                shelfPlus - shelfMinus * shelfCos - shelfSlope);

    // The all-pass pair softens square-wave spikes. The Butterworth pair rounds the wave channel's steps.
    const double allPass = radiansPerHz * 1900.0;
    const double allPassAlpha = std::sin(allPass) / 2.6;
    tone[3].set(1.0 - allPassAlpha, -2.0 * std::cos(allPass), 1.0 + allPassAlpha,
                1.0 + allPassAlpha, -2.0 * std::cos(allPass), 1.0 - allPassAlpha);
    tone[4] = tone[3];

    const double lowPass = radiansPerHz * 5000.0;
    const double lowPassCos = std::cos(lowPass);
    const double lowPassSin = std::sin(lowPass);
    const double butterworthQ[] = {0.5412, 1.3066};
    for (int stage = 0; stage < 2; ++stage) {
        const double alpha = lowPassSin / (2.0 * butterworthQ[stage]);
        tone[5 + stage].set((1.0 - lowPassCos) / 2.0, 1.0 - lowPassCos, (1.0 - lowPassCos) / 2.0,
                            1.0 + alpha, -2.0 * lowPassCos, 1.0 - alpha);
    }
    reset();
}

void GameBoyFilter::reset() {
    capacitor.fill(0.0);
    for (auto& stage : tone) {
        stage.state1.fill(0.0);
        stage.state2.fill(0.0);
    }
}

void GameBoyFilter::process(int16_t* samples, int frames) {
    for (int frame = 0; frame < frames; ++frame, samples += 2) {
        std::array<double, 2> output{samples[0] - capacitor[0], samples[1] - capacitor[1]};
        capacitor[0] = samples[0] - output[0] * charge;
        capacitor[1] = samples[1] - output[1] * charge;
        for (auto& stage : tone) {
            stage.process(output);
        }
        samples[0] = static_cast<int16_t>(std::clamp(output[0], -32768.0, 32767.0));
        samples[1] = static_cast<int16_t>(std::clamp(output[1], -32768.0, 32767.0));
    }
}

} // namespace libretrodroid
