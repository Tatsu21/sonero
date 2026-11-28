#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "audio/FrameRing.h"
#include "audio/Handoff.h"
#include "audio/win/WasapiStream.h"
#include "dsp/ChannelChain.h"

namespace sonar::audio::win {

struct WinChannelLevels {
    float peakLeft = 0.0f;
    float peakRight = 0.0f;
    bool active = false;  // playing, with at least one application captured
};

// One output channel while a processing device is in use: the applications routed
// to it, each captured with application loopback into its own ring, summed, run
// through dsp::ChannelChain and played on the channel's real output. The output's
// clock drives everything; each capture is only a writer.
//
// The captures run on the processing device's clock and the output on its own, so
// the two drift apart by a few frames a second. Each ring absorbs that: it skips
// ahead when it backs up and waits for a margin again when it runs dry — one short
// gap every minute or two instead of a growing delay.
class WinChannel {
public:
    WinChannel();
    ~WinChannel();

    WinChannel(const WinChannel&) = delete;
    WinChannel& operator=(const WinChannel&) = delete;

    // Any thread; picked up by the output thread through a Handoff, as on Linux.
    void setSettings(const dsp::ChannelChainSettings& settings);
    [[nodiscard]] dsp::ChannelChainSettings settings() const;
    void setEqualizer(const dsp::EqSettings& eq);
    [[nodiscard]] dsp::EqSettings equalizer() const;
    void setBass(const dsp::BassStageSettings& bass);
    [[nodiscard]] dsp::BassStageSettings bass() const;

    // Reading clears the peak holds.
    [[nodiscard]] WinChannelLevels takeLevels();

    // --- Control thread ---

    // Capture exactly these processes (each with its children) and play on `output`
    // (an endpoint id; "" = the default). An empty list closes everything, so an
    // idle channel costs nothing. Cheap when nothing changed.
    void update(const std::vector<std::uint32_t>& processIds, const std::wstring& output);
    void stop();

    // The processes being captured right now.
    [[nodiscard]] bool captures(std::uint32_t processId) const;

private:
    struct Source;

    void render(float* out, std::uint32_t frames);

    // The output thread's own copy. Touched only there.
    dsp::ChannelChain chain_;
    Handoff<dsp::ChannelChainSettings> settings_;
    Handoff<dsp::EqSettings> eq_;
    Handoff<dsp::BassStageSettings> bass_;
    std::vector<float> mix_;

    // The output thread reads the list; the control thread changes it, briefly, with
    // every stream involved already open or already closed.
    mutable std::mutex sourcesMutex_;
    std::vector<std::unique_ptr<Source>> sources_;
    // Processes whose capture would not open, so they are not retried every pass.
    std::unordered_set<std::uint32_t> refused_;

    WasapiStream output_;
    std::wstring outputId_;

    std::atomic<float> peakLeft_{0.0f};
    std::atomic<float> peakRight_{0.0f};
    std::atomic<bool> sawAudio_{false};
};

}  // namespace sonar::audio::win
