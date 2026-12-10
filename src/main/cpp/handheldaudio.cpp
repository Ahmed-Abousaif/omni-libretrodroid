// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"
#include "stats.h"

#include <algorithm>
#include <cmath>

namespace libretrodroid {

void Audio::initializeHandheldAudio(int32_t outputSampleRate) {
    handheld = std::make_unique<HandheldState>();
    auto& state = *handheld;
    state.baseTarget = fifoBuffer->getBufferCapacityInFrames() / 6;
    state.target = state.baseTarget;
    state.smoothedFill = state.target;
    state.secondsPerFrame = 1.0 / outputSampleRate;
    // Leave headroom at the cutoff for the small playback-rate correction and for the time stretch of a
    // display-paced ~60 Hz screen (60 / 59.73 = 1.0046).
    state.resampler.configure(baseConversionFactor * 1.009 * 1.005, scratchFrames);
    if (profile == Profile::GameBoy) state.filter.configure(inputSampleRate);
}

void Audio::discardHandheldFrames(int32_t frames) {
    if (frames <= 0) return;
    const auto count = std::min<uint32_t>(frames, fifoBuffer->getFullFramesAvailable());
    // Only the audio callback advances the FIFO reader. Skipping queued PCM needs no copy.
    fifoBuffer->setReadCounter(fifoBuffer->getReadCounter() + count);
    LRDStats::noteAudioDiscard(count);
}

oboe::DataCallbackResult Audio::onHandheldAudioReady(oboe::AudioStream* stream, int16_t* output, int32_t frames) {
    using Phase = HandheldState::Phase;
    auto& state = *handheld;
    const int32_t sampleRate = stream->getSampleRate();
    const double speed = playbackSpeed.load(std::memory_order_relaxed);
    const bool smoothing = profile == Profile::GameBoy && gameBoySmoothing.load(std::memory_order_relaxed);
    const auto fadeStep = static_cast<float>(200.0 * state.secondsPerFrame);

    auto available = static_cast<int32_t>(fifoBuffer->getFullFramesAvailable());
    if (resetHandheldAudio.exchange(false, std::memory_order_relaxed)) {
        discardHandheldFrames(available);
        available = 0;
        state.phase = Phase::Filling;
        state.gain = 0.0f;
        state.target = state.baseTarget;
        state.playedFrames = 0;
        state.lastUnderrun = -1;
        state.lastGrowth = 0;
        state.recovering = false;
    }
    if (state.speed != speed || state.smoothing != smoothing) {
        if (state.phase == Phase::Playing) state.phase = Phase::FadingOut;
        state.trimAfterFade = state.trimAfterFade || state.speed != speed;
        state.speed = speed;
        state.smoothing = smoothing;
    }

    state.playedFrames += frames;
    if (state.phase == Phase::Filling) {
        // After an underrun, resume at half the target and let the rate controller refill the rest. Waiting for
        // the full target turned every short hiccup into 40-130 ms of silence.
        const int32_t resumeLevel = state.recovering ? std::max(1, state.target / 2) : state.target;
        if (available < resumeLevel) {
            std::fill_n(output, frames * 2, int16_t{0});
            latencyTuner->tune();
            return oboe::DataCallbackResult::Continue;
        }
        state.resampler.reset();
        state.filter.reset();
        state.smoothedFill = state.recovering ? available : state.target;
        state.recovering = false;
        state.integral = 0.0;
        state.fractionalFrames = 0.0;
        state.trimAfterFade = false;
        state.phase = Phase::Playing;
    }

    const double elapsed = frames * state.secondsPerFrame;
    double adjustment = 0.0;
    if (state.phase == Phase::Playing && speed == 1.0) {
        state.smoothedFill += (available - state.smoothedFill) * std::min(1.0, elapsed / 2.0);
        const double error = std::clamp((state.smoothedFill - state.target) / state.target, -1.0, 1.0);
        state.integral = std::clamp(state.integral + error * elapsed * 0.00024, -0.006, 0.006);
        adjustment = std::clamp(error * 0.002, -0.003, 0.003) + state.integral;

        const auto steadyFrames = state.playedFrames - std::max(state.lastGrowth, state.lastUnderrun);
        if (state.target > state.baseTarget && steadyFrames >= 60LL * sampleRate) {
            state.target = std::max(state.baseTarget, state.target * 2 / 3);
            state.lastGrowth = state.playedFrames;
            state.trimAfterFade = true;
        }
        if (state.smoothedFill > state.target * 1.6) state.trimAfterFade = true;
        if (state.trimAfterFade) state.phase = Phase::FadingOut;
    }

    const double step = baseConversionFactor * timeStretch.load(std::memory_order_relaxed) * speed * (1.0 + adjustment);
    const auto maxOutputFrames = frames * step + 1.0 <= scratchFrames
        ? frames : std::max(1, static_cast<int32_t>((scratchFrames - 1) / step));
    int32_t completed = 0;
    while (state.phase == Phase::Playing && completed < frames) {
        const int32_t count = std::min(frames - completed, maxOutputFrames);
        state.fractionalFrames += count * step;
        const auto wanted = std::clamp<int32_t>(static_cast<int32_t>(std::lround(state.fractionalFrames)),
                                                0, scratchFrames);
        state.fractionalFrames -= wanted;
        const int32_t received = fifoBuffer->read(temporaryAudioBuffer.get(), wanted);
        if (received < wanted) {
            LRDStats::noteUnderrun(wanted - received);
            if (received < 8 || received < wanted * 3 / 4) {
                if (state.playedFrames >= 10LL * sampleRate &&
                    (state.lastUnderrun < 0 || state.playedFrames - state.lastUnderrun >= sampleRate)) {
                    state.target = std::min(state.baseTarget * 2, state.target * 3 / 2);
                    state.lastGrowth = state.playedFrames;
                }
                state.lastUnderrun = state.playedFrames;
                state.recovering = true;
                state.phase = Phase::FadingOut;
                break;
            }
        }

        if (state.smoothing) state.filter.process(temporaryAudioBuffer.get(), received);
        auto* chunk = output + completed * 2;
        if (speed <= 1.0 || received == 0) {
            state.resampler.process(temporaryAudioBuffer.get(), received, chunk, count,
                                    received < wanted ? 0.0 : step);
        } else {
            LinearResampler::resample(temporaryAudioBuffer.get(), received, chunk, count);
        }
        state.lastLeft = chunk[(count - 1) * 2];
        state.lastRight = chunk[(count - 1) * 2 + 1];
        for (int32_t i = 0; i < count && state.gain < 1.0f; ++i) {
            state.gain = std::min(1.0f, state.gain + fadeStep);
            chunk[i * 2] = static_cast<int16_t>(chunk[i * 2] * state.gain);
            chunk[i * 2 + 1] = static_cast<int16_t>(chunk[i * 2 + 1] * state.gain);
        }
        completed += count;
    }

    if (state.phase == Phase::FadingOut) {
        for (; completed < frames && state.gain > 0.0f; ++completed) {
            state.gain = std::max(0.0f, state.gain - fadeStep);
            output[completed * 2] = static_cast<int16_t>(state.lastLeft * state.gain);
            output[completed * 2 + 1] = static_cast<int16_t>(state.lastRight * state.gain);
        }
        if (state.gain == 0.0f) {
            state.phase = Phase::Filling;
            if (state.trimAfterFade) {
                discardHandheldFrames(static_cast<int32_t>(fifoBuffer->getFullFramesAvailable()) - state.target);
            }
        }
    }
    std::fill_n(output + completed * 2, (frames - completed) * 2, int16_t{0});
    if (LRDStats::isProfilingEnabled()) {
        const auto xruns = stream->getXRunCount();
        const double fill = 50.0 * fifoBuffer->getFullFramesAvailable() / state.target;
        LRDStats::noteAudioState(fill, xruns ? xruns.value() : 0);
    }
    latencyTuner->tune();
    return oboe::DataCallbackResult::Continue;
}

} // namespace libretrodroid
