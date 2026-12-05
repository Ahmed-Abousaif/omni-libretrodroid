// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>

namespace libretrodroid {

class GameBoyFilter {
public:
    void configure(double sampleRate);
    void reset();
    void process(int16_t* samples, int frames);

private:
    struct Biquad {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        std::array<double, 2> state1{}, state2{};
        void set(double b0, double b1, double b2, double a0, double a1, double a2);
        void process(std::array<double, 2>& samples);
    };

    std::array<Biquad, 7> tone;
    std::array<double, 2> capacitor{};
    double charge = 0.0;
};

} // namespace libretrodroid
