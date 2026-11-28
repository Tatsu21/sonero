#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "audio/FrameRing.h"
#include "audio/Handoff.h"
#include "audio/MicLevels.h"
#include "audio/win/WasapiStream.h"
#include "dsp/MicChain.h"
#include "dsp/NoiseSuppressor.h"

namespace sonar::audio::win {

// The microphone without a virtual source: the real input captured directly, the
// same noise model and dsp::MicChain the Linux build runs, and the result played on
// up to two outputs — the one the user sends it to (typically a virtual cable that
// applications record from) and, for "hear myself", the default output.
//
// The capture thread processes and writes both rings; each output thread reads its
// own, on its own clock, skipping ahead rather than letting the delay grow.
class WinMic {
public:
    WinMic();
    ~WinMic();

    WinMic(const WinMic&) = delete;
    WinMic& operator=(const WinMic&) = delete;

    // Any thread.
    void setSettings(const dsp::MicSettings& settings);
    [[nodiscard]] dsp::MicSettings settings() const;
    void setEqualizer(const dsp::EqSettings& eq);
    [[nodiscard]] dsp::EqSettings equalizer() const;
    void setNoiseSuppressionEnabled(bool on);
    [[nodiscard]] bool noiseSuppressionEnabled() const;
    void setMonitorLevel(float level);

    // Reading clears the peak holds.
    [[nodiscard]] MicLevels takeLevels();
    [[nodiscard]] float latencyMs() const;

    // --- Control thread ---

    // Capture from `input` (an endpoint id; "" = nothing), send to `output` ("" =
    // nowhere) and, with `monitorOn`, play it on the default output too. Cheap when
    // nothing changed; reopens whatever failed.
    void update(const std::wstring& input, const std::wstring& output, bool monitorOn);
    void stop();

    [[nodiscard]] bool capturing() const { return capture_.isOpen(); }

private:
    void processCapture(float* samples, std::uint32_t frames);
    void playOutput(float* out, std::uint32_t frames);
    void playMonitor(float* out, std::uint32_t frames);

    // The capture thread's own copies.
    dsp::MicChain chain_;
    dsp::NoiseSuppressor noise_;
    Handoff<dsp::MicSettings> settings_;
    Handoff<dsp::EqSettings> eq_;
    std::atomic<bool> noiseEnabled_{true};
    std::vector<float> scratch_;

    FrameRing<1> outputRing_;
    FrameRing<1> monitorRing_;
    std::atomic<bool> outputOn_{false};
    std::atomic<bool> monitorOn_{false};
    std::atomic<float> monitorGain_{1.0f};

    std::atomic<float> inputPeak_{0.0f};
    std::atomic<float> outputPeak_{0.0f};
    std::atomic<float> gateReduction_{0.0f};
    std::atomic<float> deEsserReduction_{0.0f};
    std::atomic<float> compressorReduction_{0.0f};
    std::atomic<float> limiterReduction_{0.0f};
    std::atomic<float> noiseReduction_{0.0f};
    std::atomic<float> speechProbability_{0.0f};
    std::atomic<bool> gateOpen_{false};
    std::atomic<bool> sawAudio_{false};

    WasapiStream capture_;
    WasapiStream output_;
    WasapiStream monitor_;
    std::wstring inputId_;
    std::wstring outputId_;
};

}  // namespace sonar::audio::win
