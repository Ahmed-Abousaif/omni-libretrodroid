#include "../src/main/cpp/fpssync.h"
#include "../src/main/cpp/resamplers/gameboyfilter.h"
#include "../src/main/cpp/resamplers/linearresampler.h"
#include "../src/main/cpp/resamplers/streamresampler.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void checkPacing() {
    constexpr double fps = 4194304.0 / 70224.0;
    for (int displayRate : {90, 120}) {
        libretrodroid::FPSSync pacing(fps, displayRate, true);
        check(pacing.usesExactContentRate(), "Mismatched screens should pace the handheld core exactly");
        int frames = 0;
        for (int tick = 0; tick < 60 * displayRate; ++tick) {
            const auto now = libretrodroid::TimePoint{} + std::chrono::nanoseconds(1000000000LL * tick / displayRate);
            const auto ran = pacing.advanceExactFrames(now);
            check(ran <= 1, "A faster screen should never need more than one core frame per refresh");
            frames += ran;
        }
        check(std::abs(frames - fps * 60.0) < 1.0, "Hardware refresh changed the handheld core rate");
        check(pacing.getTimeStretchFactor() == 1.0, "Handheld audio must use the core sample rate");
    }

    // A matching screen drives the core once per refresh, like every other core, and stretches audio to match.
    // Exact pacing against 60 Hz repeats a picture every ~3.7 s and jitters between 0 and 2 runs per refresh.
    libretrodroid::FPSSync matched(fps, 60, true);
    check(!matched.usesExactContentRate(), "A matching screen must stay display-paced");
    check(matched.advanceFrames() == 1, "Display pacing must run one core frame per refresh");
    // Once per 60 Hz refresh, the core makes 60 / fps seconds of audio every second.
    check(matched.getTimeStretchFactor() == 60.0 / fps, "Display-paced handheld audio must be stretched");
    matched.setSoftwarePace(true);
    check(matched.getTimeStretchFactor() == 1.0, "Software pacing runs the core on its own clock, so no stretch");

    libretrodroid::FPSSync pacing(fps, 120, true);
    const auto start = libretrodroid::TimePoint{};
    check(pacing.advanceExactFrames(start) == 1, "Core must run immediately at launch");
    const auto stall = start + std::chrono::milliseconds(200);
    check(pacing.advanceExactFrames(stall) == 2, "Catch-up should be bounded to two frames");
    check(pacing.advanceExactFrames(stall) == 0, "Catch-up must drop the remaining debt");
    const auto interval = std::chrono::nanoseconds(std::llround(1e9 / fps));
    check(pacing.advanceExactFrames(start + interval * 12) == 1, "Pacing should resume on the original phase");

    libretrodroid::FPSSync single(fps, 120, true);
    single.setMaxCatchUpFrames(1);
    check(single.advanceExactFrames(start) == 1, "Core must run immediately at launch");
    check(single.advanceExactFrames(stall) == 1, "Disabled catch-up must run a single frame");
    check(single.advanceExactFrames(stall + std::chrono::seconds(1)) == 1, "A long pause should reset the clock");

    libretrodroid::FPSSync legacy(fps, 60);
    check(!legacy.usesExactContentRate() && legacy.advanceFrames() == 1, "Legacy display pacing changed");
    check(legacy.getTimeStretchFactor() == 60.0 / fps, "Legacy sample-rate calculation changed");
}

std::vector<int16_t> renderTone(int inputRate, int frequency, const std::vector<int>& blockSizes) {
    constexpr int outputRate = 48000;
    constexpr int outputFrames = outputRate;
    constexpr double pi = 3.14159265358979323846;
    const double step = static_cast<double>(inputRate) / outputRate;
    libretrodroid::StreamResampler resampler;
    resampler.configure(step, inputRate + 1);
    std::vector<int16_t> input((inputRate + 1) * 2);
    std::vector<int16_t> output(outputFrames * 2);
    for (int frame = 0; frame <= inputRate; ++frame) {
        const auto sample = static_cast<int16_t>(18000.0 * std::sin(2.0 * pi * frame * frequency / inputRate));
        input[frame * 2] = sample;
        input[frame * 2 + 1] = -sample;
    }
    int fed = 0;
    int out = 0;
    size_t block = 0;
    while (out < outputFrames) {
        const int count = std::min(blockSizes[block++ % blockSizes.size()], outputFrames - out);
        const auto end = static_cast<int>(std::lround((out + count) * step));
        resampler.process(input.data() + fed * 2, end - fed, output.data() + out * 2, count, step);
        out += count;
        fed = end;
    }
    return output;
}

double rms(const std::vector<int16_t>& output) {
    double squares = 0;
    for (size_t i = 512; i < output.size(); ++i) {
        squares += static_cast<double>(output[i]) * output[i];
    }
    return std::sqrt(squares / (output.size() - 512));
}

void checkResampler() {
    for (int inputRate : {32768, 65536}) {
        const auto whole = renderTone(inputRate, 886, {48000});
        // One-frame bursts include valid callbacks whose input advance rounds to zero.
        const auto split = renderTone(inputRate, 886, {1, 1, 2, 191, 37, 1, 240, 1280, 3});
        for (size_t i = 0; i < split.size(); ++i) {
            check(std::abs(split[i] - whole[i]) <= 2, "Changing callback sizes changed the waveform");
        }
        check(rms(split) > 12000.0, "Resampler lost an audible held tone");
    }
    const auto aboveNyquist = renderTone(65536, 31000, {191, 240, 1});
    check(rms(aboveNyquist) < 150.0, "GBA downsampling aliased treble back into the audible range");
    const auto passBand = renderTone(65536, 18000, {191, 240, 1});
    check(rms(passBand) > 12000.0, "GBA downsampling attenuated the useful passband");
}

void checkLinearResampler() {
    const int16_t stereo[] = {12000, -2000, -8000, 7000};
    int16_t output[8] {};
    libretrodroid::LinearResampler::resample(stereo, 2, output, 2);
    check(std::equal(stereo, stereo + 4, output), "Equal-rate conversion changed the PCM");
    libretrodroid::LinearResampler::resample(stereo, 2, output, 4);
    const int16_t upsampled[] = {12000, -2000, 2000, 2500, -8000, 7000, -8000, 7000};
    check(std::equal(upsampled, upsampled + 8, output), "Linear interpolation changed channel order or tail");
    libretrodroid::LinearResampler::resample(nullptr, 0, output, 4);
    check(std::all_of(output, output + 8, [](int16_t sample) { return sample == 0; }),
          "An empty legacy burst did not output silence");
}

void checkGameBoyFilter() {
    libretrodroid::GameBoyFilter filter;
    filter.configure(32768.0);
    std::vector<int16_t> samples(32768 * 2, 0);
    for (size_t i = 0; i < samples.size(); i += 2) samples[i] = 10000;
    filter.process(samples.data(), static_cast<int>(samples.size() / 2));
    for (size_t i = samples.size() - 1024; i < samples.size(); ++i) {
        check(std::abs(samples[i]) <= 1, "Game Boy output capacitor did not remove a DC step");
    }
    for (size_t i = 1; i < samples.size(); i += 2) {
        check(samples[i] == 0, "Game Boy tone filter mixed the stereo channels");
    }
}

} // namespace

int main() {
    checkPacing();
    checkResampler();
    checkLinearResampler();
    checkGameBoyFilter();
    std::cout << "PASS: native cadence, bounded catch-up, callback continuity, passband, anti-aliasing, stereo conversion\n";
}
