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

#include "log.h"

#include "audio.h"
#include "stats.h"
#include <algorithm>
#include <cmath>
#include <memory>

namespace libretrodroid {

Audio::Audio(int32_t sampleRate, double refreshRate, bool preferLowLatencyAudio, Profile profile)
    : recovery(std::make_shared<StreamRecovery>(*this)),
      inputSampleRate(sampleRate),
      useLowLatencyStream(preferLowLatencyAudio && oboe::AudioStreamBuilder::isAAudioRecommended()),
      profile(profile) {
    LOGI("Audio initialization has been called with input sample rate %d", sampleRate);
    if (sampleRate <= 0 || refreshRate <= 0.0) return;

    const double videoFrames = useLowLatencyStream ? 4.5 : 8.0;
    const double minimumLatency = useLowLatencyStream ? 24.0 : 48.0;
    const double maxLatency = std::max(videoFrames * 1000.0 / refreshRate, minimumLatency);
    LOGI("Average audio latency set to: %f ms", maxLatency * 0.5);
    const int32_t legacyCapacity = std::max(2, static_cast<int32_t>(sampleRate * maxLatency / 1000.0));
    const int32_t capacity = profile == Profile::Legacy ? legacyCapacity : std::max(32, legacyCapacity / 2) * 6;
    fifoBuffer = std::make_unique<oboe::FifoBuffer>(sizeof(int16_t) * 2, capacity);
    scratchFrames = legacyCapacity;
    temporaryAudioBuffer = std::make_unique<int16_t[]>(scratchFrames * 2);
    std::lock_guard lock(recovery->mutex);
    initializeStream();
}

Audio::~Audio() {
    std::shared_ptr<oboe::AudioStream> oldStream;
    {
        // The Oboe error worker may outlive the Audio object and its data callback.
        std::lock_guard lock(recovery->mutex);
        recovery->owner = nullptr;
        oldStream = std::move(stream);
    }
    if (oldStream) oldStream->close();
}

bool Audio::initializeStream() {
    LOGI("Using low latency stream: %d", useLowLatencyStream);

    oboe::AudioStreamBuilder builder;
    builder.setChannelCount(2);
    builder.setDirection(oboe::Direction::Output);
    builder.setFormat(oboe::AudioFormat::I16);
    builder.setDataCallback(this);
    builder.setErrorCallback(recovery);
    builder.setUsage(oboe::Usage::Game);
    builder.setContentType(oboe::ContentType::Sonification);

    if (useLowLatencyStream) {
        builder.setPerformanceMode(oboe::PerformanceMode::LowLatency);
        builder.setSharingMode(oboe::SharingMode::Shared);
    } else if (profile == Profile::Legacy) {
        builder.setFramesPerCallback(scratchFrames / 5);
    }

    oboe::Result result = builder.openStream(stream);
    if (result == oboe::Result::OK) {
        baseConversionFactor = (double) inputSampleRate / stream->getSampleRate();
        latencyTuner = std::make_unique<oboe::LatencyTuner>(*stream);
        if (profile != Profile::Legacy) {
            initializeHandheldAudio(stream->getSampleRate());
        } else {
            framesToSubmit = 0.0;
            errorIntegral = 0.0;
            fadingIn = true;
        }
        return true;
    } else {
        LOGE("Failed to create stream. Error: %s", oboe::convertToText(result));
        stream = nullptr;
        latencyTuner = nullptr;
        return false;
    }
}

void Audio::start() {
    std::lock_guard lock(recovery->mutex);
    startRequested = true;
    // On the first start, queued frames are fresh. Only a restart needs to clear stale audio.
    if (profile != Profile::Legacy) {
        if (handheldStarted) resetHandheldAudio.store(true, std::memory_order_relaxed);
        handheldStarted = true;
    }
    if (stream != nullptr)
        stream->requestStart();
}

void Audio::stop() {
    std::lock_guard lock(recovery->mutex);
    startRequested = false;
    if (stream != nullptr)
        stream->requestStop();
}

void Audio::updateStretch(size_t frames) {
    const auto now = std::chrono::steady_clock::now();
    if (stretchWindowStart.time_since_epoch().count() == 0) {
        stretchWindowStart = now;
    }
    stretchWindowFrames += frames;
    const double elapsed = std::chrono::duration<double>(now - stretchWindowStart).count();
    if (elapsed < 0.5) {
        return;
    }

    // Slow motion feeds samples at a fraction of the rate on purpose; measure against that rate.
    const double expectedRate = inputSampleRate * timeStretch.load(std::memory_order_relaxed)
        * std::min(1.0, playbackSpeed.load(std::memory_order_relaxed));
    const double ratio = (static_cast<double>(stretchWindowFrames) / elapsed) / expectedRate;
    stretchWindowFrames = 0;
    stretchWindowStart = now;

    const bool wantStretch = playbackSpeed < 1.05 && ratio < 0.95;
    if (wantStretch) {
        if (!soundTouch) {
            soundTouch = std::make_unique<soundtouch::SoundTouch>();
            soundTouch->setSampleRate(inputSampleRate);
            soundTouch->setChannels(2);
            // Stretching only runs while the emulator is already behind, so keep it cheap.
            soundTouch->setSetting(SETTING_USE_QUICKSEEK, 1);
            soundTouch->setSetting(SETTING_USE_AA_FILTER, 1);
            soundTouch->setSetting(SETTING_SEQUENCE_MS, 30);
            soundTouch->setSetting(SETTING_SEEKWINDOW_MS, 20);
            soundTouch->setSetting(SETTING_OVERLAP_MS, 10);
        }
        fullSpeedMs = 0.0;
        if (!stretching.load()) {
            soundTouch->clear();
            stretching.store(true);
        }
        lastStretchRatio = std::clamp(ratio, 0.25, 1.0);
        soundTouch->setTempo(lastStretchRatio);
        return;
    }

    if (!stretching.load()) {
        return;
    }
    if (ratio > 0.98) {
        fullSpeedMs += elapsed * 1000.0;
        if (fullSpeedMs >= 1000.0) {
            stretching.store(false);
            soundTouch->clear();
            fullSpeedMs = 0.0;
        }
        return;
    }
    fullSpeedMs = 0.0;
    lastStretchRatio = std::clamp(ratio, 0.25, 1.0);
    soundTouch->setTempo(lastStretchRatio);
}

void Audio::write(const int16_t *data, size_t frames) {
    if (!fifoBuffer || frames == 0) {
        return;
    }
    if (profile != Profile::Legacy) {
        const auto written = std::max(0, fifoBuffer->write(data, frames));
        LRDStats::noteAudioDiscard(frames - written);
        return;
    }
    updateStretch(frames);
    if (stretching.load() && soundTouch) {
        stretchInput.resize(frames * 2);
        for (size_t i = 0; i < frames * 2; ++i) {
            stretchInput[i] = data[i] / 32768.0f;
        }
        const double capacity = fifoBuffer->getBufferCapacityInFrames();
        const double available = fifoBuffer->getFullFramesAvailable();
        const double fill = capacity > 0.0 ? available / capacity : 0.5;
        const double bias = std::clamp((fill - 0.75) * 0.05, -0.02, 0.02);
        soundTouch->setTempo(std::clamp(lastStretchRatio * (1.0 + bias), 0.25, 1.0));
        soundTouch->putSamples(stretchInput.data(), static_cast<uint>(frames));
        const uint outCapacity = static_cast<uint>(std::max<size_t>(frames * 2, 256));
        stretchOutput.resize(outCapacity * 2);
        uint received = 0;
        while ((received = soundTouch->receiveSamples(stretchOutput.data(), outCapacity)) > 0) {
            stretchPcm.resize(received * 2);
            for (uint i = 0; i < received * 2; ++i) {
                float sample = std::clamp(stretchOutput[i], -1.0f, 1.0f);
                stretchPcm[i] = static_cast<int16_t>(sample * 32767.0f);
            }
            fifoBuffer->write(stretchPcm.data(), received);
            if (received < outCapacity) {
                break;
            }
        }
    } else {
        fifoBuffer->write(data, frames);
    }
}

void Audio::setPlaybackSpeed(double speed) {
    playbackSpeed.store(std::max(0.25, speed), std::memory_order_relaxed);
}

oboe::DataCallbackResult Audio::onAudioReady(oboe::AudioStream* stream, void* audioData, int32_t frames) {
    if (frames <= 0) return oboe::DataCallbackResult::Continue;
    auto* output = static_cast<int16_t*>(audioData);
    if (profile != Profile::Legacy) return onHandheldAudioReady(stream, output, frames);

    const int32_t outputRate = stream->getSampleRate();
    const double correction = computeDynamicBufferConversionFactor(
        static_cast<double>(frames) / (outputRate > 0 ? outputRate : 48000));
    const double step = baseConversionFactor * timeStretch.load(std::memory_order_relaxed) * correction
        * playbackSpeed.load(std::memory_order_relaxed);
    // Big audio bursts at fast-forward can exceed the input scratch buffer.
    const auto maxOutput = frames * step + 1.0 <= scratchFrames
        ? frames : std::max(1, static_cast<int32_t>((scratchFrames - 1) / step));
    for (int32_t done = 0; done < frames;) {
        const auto count = std::min(maxOutput, frames - done);
        framesToSubmit += count * step;
        const auto rounded = std::lround(framesToSubmit);
        framesToSubmit -= rounded;
        const auto wanted = static_cast<int32_t>(std::clamp(rounded, 0L, static_cast<long>(scratchFrames)));
        const auto received = std::max(0, fifoBuffer->read(temporaryAudioBuffer.get(), wanted));
        fadeBuffer(temporaryAudioBuffer.get(), received, wanted);
        LinearResampler::resample(temporaryAudioBuffer.get(), wanted, output + done * 2, count);
        done += count;
    }
    if (LRDStats::isProfilingEnabled()) {
        const auto xruns = stream->getXRunCount();
        const double fill = 100.0 * fifoBuffer->getFullFramesAvailable() / fifoBuffer->getBufferCapacityInFrames();
        LRDStats::noteAudioState(fill, xruns ? xruns.value() : 0);
    }
    if (!stretching.load(std::memory_order_relaxed)) latencyTuner->tune();
    return oboe::DataCallbackResult::Continue;
}

void Audio::fadeBuffer(int16_t* buffer, int32_t readFrames, int32_t wantedFrames) {
    if (wantedFrames == 0) return;
    if (readFrames == wantedFrames && fadingIn) {
        const auto fadeFrames = std::min(readFrames, 96);
        for (int32_t i = 0; i < fadeFrames; ++i) {
            const float gain = static_cast<float>(i + 1) / fadeFrames;
            buffer[i * 2] = static_cast<int16_t>(buffer[i * 2] * gain);
            buffer[i * 2 + 1] = static_cast<int16_t>(buffer[i * 2 + 1] * gain);
        }
        fadingIn = false;
    }
    if (readFrames > 0) {
        lastOutputLeft = buffer[readFrames * 2 - 2];
        lastOutputRight = buffer[readFrames * 2 - 1];
    }
    if (readFrames < wantedFrames) {
        const auto missing = wantedFrames - readFrames;
        LRDStats::noteUnderrun(missing);
        const auto fadeFrames = std::min(missing, 96);
        auto* tail = buffer + readFrames * 2;
        for (int32_t i = 0; i < fadeFrames; ++i) {
            const float gain = 1.0f - static_cast<float>(i + 1) / fadeFrames;
            tail[i * 2] = static_cast<int16_t>(lastOutputLeft * gain);
            tail[i * 2 + 1] = static_cast<int16_t>(lastOutputRight * gain);
        }
        std::fill_n(tail + fadeFrames * 2, (missing - fadeFrames) * 2, int16_t{0});
        lastOutputLeft = 0;
        lastOutputRight = 0;
        fadingIn = true;
    }
}

// Adjust consumption against half-full. Bound the integral itself so it can recover after a stall.
double Audio::computeDynamicBufferConversionFactor(double dt) {
    if (stretching.load(std::memory_order_relaxed)) return 1.0;
    const double fill = static_cast<double>(fifoBuffer->getFullFramesAvailable()) / fifoBuffer->getBufferCapacityInFrames();
    const double error = 1.0 - 2.0 * fill;
    if (fill < 0.10) {
        const auto now = std::chrono::steady_clock::now();
        if (!lowFillActive) {
            lowFillActive = true;
            lowFillSince = now;
        } else if (now - lowFillSince > std::chrono::milliseconds(100)) {
            errorIntegral = 0.0;
        }
    } else {
        lowFillActive = false;
        if (fill <= 0.90) errorIntegral = std::clamp(errorIntegral + ki * error * dt, -maxi, maxi);
    }
    return 1.0 - (std::clamp(kp * error, -maxp, maxp) + errorIntegral);
}

void Audio::StreamRecovery::onErrorAfterClose(oboe::AudioStream* oldStream, oboe::Result result) {
    LOGI("Stream error in oboe::onErrorAfterClose %s", oboe::convertToText(result));
    std::lock_guard lock(mutex);
    if (!owner || owner->stream.get() != oldStream) return;
    owner->stream.reset();
    if (result == oboe::Result::ErrorDisconnected && owner->initializeStream() && owner->startRequested) {
        if (owner->profile != Profile::Legacy) owner->resetHandheldAudio.store(true, std::memory_order_relaxed);
        owner->stream->requestStart();
    }
}

} //namespace libretrodroid
