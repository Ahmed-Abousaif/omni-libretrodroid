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

#ifndef LIBRETRODROID_AUDIO_H
#define LIBRETRODROID_AUDIO_H

#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>
#include <oboe/Oboe.h>
#include <oboe/FifoBuffer.h>
#include <SoundTouch.h>

#include "resamplers/linearresampler.h"
#include "resamplers/gameboyfilter.h"
#include "resamplers/streamresampler.h"

namespace libretrodroid {

class Audio: public oboe::AudioStreamDataCallback {
public:
    enum class Profile { Legacy, GameBoy, GameBoyAdvance };
    Audio(int32_t sampleRate, double refreshRate, bool preferLowLatencyAudio, Profile profile = Profile::Legacy);
    ~Audio() override;

    void start();
    void stop();

    oboe::DataCallbackResult onAudioReady(
        oboe::AudioStream *oboeStream,
        void *audioData,
        int32_t numFrames
    ) override;

    void write(const int16_t *data, size_t frames);
    void setPlaybackSpeed(double speed);
    /** How much faster than the core's nominal sample rate audio arrives, from frame pacing. */
    void setTimeStretch(double stretch) { timeStretch.store(stretch, std::memory_order_relaxed); }
    void setGameBoySmoothing(bool enabled) { gameBoySmoothing.store(enabled, std::memory_order_relaxed); }

private:
    struct StreamRecovery : oboe::AudioStreamErrorCallback {
        explicit StreamRecovery(Audio& audio) : owner(&audio) {}
        void onErrorAfterClose(oboe::AudioStream* oldStream, oboe::Result result) override;

        std::mutex mutex;
        Audio* owner;
    };

    double computeDynamicBufferConversionFactor(double dt);
    bool initializeStream();
    void updateStretch(size_t frames);
    void fadeBuffer(int16_t* buffer, int32_t readFrames, int32_t wantedFrames);
    void initializeHandheldAudio(int32_t outputSampleRate);
    oboe::DataCallbackResult onHandheldAudioReady(oboe::AudioStream* stream, int16_t* output, int32_t frames);
    void discardHandheldFrames(int32_t frames);

private:
    const double kp = 0.006;
    // Integral gain per second of audio. The controller used to be fed frames/1000 as its time step
    // (48x a real second at 48 kHz), and the gains were tuned against that, so this keeps that response.
    const double ki = 0.00002 * 48.0;
    const double maxp = 0.003;
    const double maxi = 0.005;

    std::unique_ptr<oboe::FifoBuffer> fifoBuffer = nullptr;
    std::unique_ptr<int16_t[]> temporaryAudioBuffer = nullptr;
    int32_t scratchFrames = 0;

    std::shared_ptr<StreamRecovery> recovery;
    std::shared_ptr<oboe::AudioStream> stream;
    std::unique_ptr<oboe::LatencyTuner> latencyTuner = nullptr;

    bool startRequested = false;
    const int32_t inputSampleRate;
    const bool useLowLatencyStream;

    double baseConversionFactor = 1.0;

    double framesToSubmit = 0.0;
    double errorIntegral = 0.0;

    std::atomic<double> playbackSpeed { 1.0 };
    std::atomic<double> timeStretch { 1.0 };

    std::unique_ptr<soundtouch::SoundTouch> soundTouch;
    std::atomic<bool> stretching { false };
    std::chrono::steady_clock::time_point stretchWindowStart {};
    size_t stretchWindowFrames = 0;
    double fullSpeedMs = 0.0;
    double lastStretchRatio = 1.0;
    std::vector<float> stretchInput;
    std::vector<float> stretchOutput;
    std::vector<int16_t> stretchPcm;

    int16_t lastOutputLeft = 0;
    int16_t lastOutputRight = 0;
    bool fadingIn = false;
    bool lowFillActive = false;
    std::chrono::steady_clock::time_point lowFillSince {};

    struct HandheldState {
        enum class Phase { Filling, Playing, FadingOut };
        StreamResampler resampler;
        GameBoyFilter filter;
        Phase phase = Phase::Filling;
        int32_t baseTarget = 0;
        int32_t target = 0;
        double secondsPerFrame = 0.0;
        int64_t playedFrames = 0;
        int64_t lastUnderrun = -1;
        int64_t lastGrowth = 0;
        double smoothedFill = 0.0;
        double integral = 0.0;
        double fractionalFrames = 0.0;
        double speed = 1.0;
        float gain = 0.0f;
        int16_t lastLeft = 0;
        int16_t lastRight = 0;
        bool trimAfterFade = false;
        bool recovering = false;
        bool smoothing = false;
    };
    const Profile profile;
    std::unique_ptr<HandheldState> handheld;
    std::atomic<bool> gameBoySmoothing { true };
    bool handheldStarted = false;
    std::atomic<bool> resetHandheldAudio { false };
};

} // namespace libretrodroid

#endif //LIBRETRODROID_AUDIO_H
