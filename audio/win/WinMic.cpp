#include "audio/win/WinMic.h"

#include <algorithm>
#include <cmath>

#include "audio/win/WinUtil.h"
#include "core/Log.h"
#include "dsp/DspMath.h"

namespace sonar::audio::win {

namespace {

constexpr std::uint32_t kRingSize = 16384;
// Processing block. WASAPI hands over 10 ms packets; this is room for many.
constexpr int kMaxBlock = 8192;
// Each output runs on its own clock, so past this backlog it skips ahead rather
// than let the delay on the voice grow.
constexpr std::uint32_t kMaxBacklog = 1920;  // 40 ms
constexpr std::uint32_t kSkipTo = 960;       // 20 ms

void storeMax(std::atomic<float>& slot, float value) {
    if (value > slot.load(std::memory_order_relaxed)) slot.store(value, std::memory_order_relaxed);
}

// Mono ring into a stereo output buffer, silence on underrun.
void drain(FrameRing<1>& ring, float* out, std::uint32_t frames, float gain) {
    std::uint32_t available = ring.available();
    if (available > kMaxBacklog) {
        ring.consume(available - kSkipTo);
        available = kSkipTo;
    }
    const std::uint32_t taken = std::min(frames, available);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float sample = i < taken ? *ring.frame(i) * gain : 0.0f;
        out[i * 2] = sample;
        out[i * 2 + 1] = sample;
    }
    ring.consume(taken);
}

}  // namespace

WinMic::WinMic() : scratch_(kMaxBlock, 0.0f), outputRing_(kRingSize), monitorRing_(kRingSize) {
    const float rate = static_cast<float>(WasapiStream::kSampleRate);
    chain_.prepare(rate);
    noise_.prepare(rate);
    const dsp::MicSettings initial = dsp::presetSettings(dsp::MicPreset::Podcast);
    settings_.amend([&](dsp::MicSettings& s) { s = initial; });
    chain_.setSettings(initial);
    noiseEnabled_.store(initial.noiseSuppression, std::memory_order_relaxed);
}

WinMic::~WinMic() { stop(); }

void WinMic::setSettings(const dsp::MicSettings& settings) {
    noiseEnabled_.store(settings.noiseSuppression, std::memory_order_relaxed);
    settings_.set(settings);
}

dsp::MicSettings WinMic::settings() const { return settings_.get(); }
void WinMic::setEqualizer(const dsp::EqSettings& eq) { eq_.set(eq); }
dsp::EqSettings WinMic::equalizer() const { return eq_.get(); }

void WinMic::setNoiseSuppressionEnabled(bool on) {
    settings_.amend([on](dsp::MicSettings& s) { s.noiseSuppression = on; });
    noiseEnabled_.store(on, std::memory_order_relaxed);
}

bool WinMic::noiseSuppressionEnabled() const {
    return noiseEnabled_.load(std::memory_order_relaxed);
}

void WinMic::setMonitorLevel(float level) {
    monitorGain_.store(std::clamp(level, 0.0f, 1.0f), std::memory_order_relaxed);
}

float WinMic::latencyMs() const {
    const int samples = chain_.latencySamples() + noise_.latencySamples();
    return 1000.0f * static_cast<float>(samples) / static_cast<float>(WasapiStream::kSampleRate);
}

MicLevels WinMic::takeLevels() {
    MicLevels levels;
    levels.inputPeak = inputPeak_.exchange(0.0f, std::memory_order_relaxed);
    levels.outputPeak = outputPeak_.exchange(0.0f, std::memory_order_relaxed);
    levels.gateReductionDb = gateReduction_.load(std::memory_order_relaxed);
    levels.deEsserReductionDb = deEsserReduction_.load(std::memory_order_relaxed);
    levels.compressorReductionDb = compressorReduction_.load(std::memory_order_relaxed);
    levels.limiterReductionDb = limiterReduction_.load(std::memory_order_relaxed);
    levels.noiseReductionDb = noiseReduction_.load(std::memory_order_relaxed);
    levels.speechProbability = speechProbability_.load(std::memory_order_relaxed);
    levels.gateOpen = gateOpen_.load(std::memory_order_relaxed);
    levels.active = capture_.isOpen() && sawAudio_.load(std::memory_order_relaxed);
    return levels;
}

// --- Control thread -----------------------------------------------------------

void WinMic::update(const std::wstring& input, const std::wstring& output, bool monitorOn) {
    if (input.empty()) {
        stop();
        return;
    }

    // Outputs before the capture, so nothing is written into a ring whose reader is
    // being replaced. A ring is flushed only while its reader is closed.
    if (output.empty()) {
        outputOn_.store(false, std::memory_order_relaxed);
        output_.close();
        outputId_.clear();
    } else if (!output_.isOpen() || output_.failed() || output != outputId_) {
        output_.close();
        outputRing_.consume(outputRing_.available());
        outputId_ = output;
        const bool opened = output_.openRender(output, 2, [this](float* out, std::uint32_t frames) {
            playOutput(out, frames);
        });
        outputOn_.store(opened, std::memory_order_relaxed);
        if (!opened) log::warn("Microphone: could not open its output {}", toUtf8(output));
    }

    if (!monitorOn) {
        monitorOn_.store(false, std::memory_order_relaxed);
        monitor_.close();
    } else if (!monitor_.isOpen() || monitor_.failed()) {
        monitor_.close();
        monitorRing_.consume(monitorRing_.available());
        const bool opened = monitor_.openRender({}, 2, [this](float* out, std::uint32_t frames) {
            playMonitor(out, frames);
        });
        monitorOn_.store(opened, std::memory_order_relaxed);
    }

    if (!capture_.isOpen() || capture_.failed() || input != inputId_) {
        capture_.close();
        inputId_ = input;
        sawAudio_.store(false, std::memory_order_relaxed);
        if (!capture_.openCapture(input, 1, [this](float* samples, std::uint32_t frames) {
                processCapture(samples, frames);
            })) {
            log::warn("Microphone: could not capture from {}", toUtf8(input));
        } else {
            log::info("Microphone: capturing from {}", toUtf8(input));
        }
    }
}

void WinMic::stop() {
    capture_.close();
    output_.close();
    monitor_.close();
    inputId_.clear();
    outputId_.clear();
    outputOn_.store(false, std::memory_order_relaxed);
    monitorOn_.store(false, std::memory_order_relaxed);
    sawAudio_.store(false, std::memory_order_relaxed);
}

// --- Realtime -----------------------------------------------------------------

void WinMic::processCapture(float* samples, std::uint32_t frames) {
    const dsp::ScopedFlushDenormals ftz;
    settings_.take([this](const auto& s) { chain_.setSettings(s); });
    eq_.take([this](const auto& eq) { chain_.setEqualizer(eq); });
    noise_.setEnabled(noiseEnabled_.load(std::memory_order_relaxed));

    int count = static_cast<int>(frames);
    while (count > 0) {
        const int block = std::min(count, kMaxBlock);
        std::copy_n(samples, block, scratch_.begin());

        float inPeak = 0.0f;
        for (int i = 0; i < block; ++i) {
            inPeak = std::max(inPeak, std::abs(scratch_[static_cast<std::size_t>(i)]));
        }
        storeMax(inputPeak_, inPeak);

        // The model first, so the gate judges a floor with the room already removed.
        noise_.process(scratch_.data(), block);
        chain_.process(scratch_.data(), block);

        const dsp::MicMeters meters = chain_.meters();
        gateReduction_.store(meters.gateReductionDb, std::memory_order_relaxed);
        deEsserReduction_.store(meters.deEsserReductionDb, std::memory_order_relaxed);
        compressorReduction_.store(meters.compressorReductionDb, std::memory_order_relaxed);
        limiterReduction_.store(meters.limiterReductionDb, std::memory_order_relaxed);
        gateOpen_.store(meters.gateOpen, std::memory_order_relaxed);
        noiseReduction_.store(noise_.reductionDb(), std::memory_order_relaxed);
        speechProbability_.store(noise_.speechProbability(), std::memory_order_relaxed);

        float outPeak = 0.0f;
        for (int i = 0; i < block; ++i) {
            outPeak = std::max(outPeak, std::abs(scratch_[static_cast<std::size_t>(i)]));
        }
        storeMax(outputPeak_, outPeak);

        const auto n = static_cast<std::uint32_t>(block);
        if (outputOn_.load(std::memory_order_relaxed)) outputRing_.push(scratch_.data(), n);
        if (monitorOn_.load(std::memory_order_relaxed)) monitorRing_.push(scratch_.data(), n);

        samples += block;
        count -= block;
    }
    sawAudio_.store(true, std::memory_order_relaxed);
}

void WinMic::playOutput(float* out, std::uint32_t frames) { drain(outputRing_, out, frames, 1.0f); }

void WinMic::playMonitor(float* out, std::uint32_t frames) {
    drain(monitorRing_, out, frames, monitorGain_.load(std::memory_order_relaxed));
}

}  // namespace sonar::audio::win
