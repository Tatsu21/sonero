#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "audio/IAppRouter.h"
#include "audio/IAudioBackend.h"
#include "audio/IAudioDevices.h"
#include "audio/IChannelController.h"
#include "audio/IDirectRouting.h"
#include "audio/IEqualizerController.h"
#include "audio/IMicrophoneController.h"

namespace sonar::audio {

// The Windows backend: WASAPI and the audio session API directly, with no driver
// and no virtual devices of its own. See IDirectRouting for the shape that forces.
//
// A channel is the set of applications routed to it:
//  - by default it drives their own Windows sessions — volume, mute and balance — and
//    reads their meters, and its output selection moves them to that device;
//  - with a processing device (picked automatically, or chosen), its applications are
//    moved there instead and
//    captured from it, run through the channel's full chain, and played on the
//    channel's output. An application that will not move (one that picked its own
//    device) stays under session control, so it is never silent and never doubled.
//
// Every COM call happens on one control thread; the interface methods record what
// the UI asked for and wake it. Audio runs on WASAPI threads owned by the engines.
class WasapiManager final : public IAudioBackend,
                            public IAppRouter,
                            public IChannelController,
                            public IEqualizerController,
                            public IMicrophoneController,
                            public IAudioDevices,
                            public IDirectRouting {
public:
    WasapiManager();
    ~WasapiManager() override;

    WasapiManager(const WasapiManager&) = delete;
    WasapiManager& operator=(const WasapiManager&) = delete;

    // --- IAudioBackend ---
    bool initialize() override;
    void shutdown() override;
    [[nodiscard]] BackendState state() const noexcept override;
    [[nodiscard]] bool isAvailable() const noexcept override;
    [[nodiscard]] std::string_view name() const noexcept override { return "Windows Audio"; }
    [[nodiscard]] AudioServerInfo serverInfo() const override;

    // --- IAppRouter ---
    [[nodiscard]] std::vector<AppStream> applications() const override;
    bool assign(std::uint32_t appId, ChannelId channel) override;
    [[nodiscard]] std::uint64_t revision() const override;

    // --- IChannelController ---
    void setChannelVolume(ChannelId id, float volume) override;
    void setChannelBalance(ChannelId id, float balance) override;
    void setStreamLevel(ChannelId id, float level) override;
    [[nodiscard]] float streamLevel(ChannelId id) const override;
    void setChannelGain(ChannelId id, float gain) override;
    void setChannelMute(ChannelId id, bool muted) override;
    [[nodiscard]] ChannelLevel channelLevel(ChannelId id) override;
    void setChannelOutput(ChannelId id, const std::string& deviceName) override;
    [[nodiscard]] std::string channelOutput(ChannelId id) const override;

    // --- IEqualizerController ---
    void applyEqualizer(ChannelId id, const dsp::EqSettings& settings) override;
    void applyBassStage(ChannelId id, const dsp::BassStageSettings& settings) override;

    // --- IMicrophoneController ---
    void setMicSettings(const dsp::MicSettings& settings) override;
    [[nodiscard]] dsp::MicSettings micSettings() const override;
    [[nodiscard]] MicLevels micLevels() override;
    void setMicNoiseSuppression(bool on) override;
    [[nodiscard]] bool micNoiseSuppression() const override;
    [[nodiscard]] bool micNoiseSuppressionAvailable() const override;
    [[nodiscard]] std::string_view micNoiseSuppressionBackend() const override;
    [[nodiscard]] std::vector<MicInputDevice> micInputDevices() const override;
    [[nodiscard]] std::uint64_t micInputRevision() const override;
    bool setMicCaptureDevice(const std::string& nodeName) override;
    [[nodiscard]] std::string micCaptureDevice() const override;
    [[nodiscard]] std::string micActiveCaptureDevice() const override;
    [[nodiscard]] std::string micDefaultInput() const override;
    void setMicLive(bool live) override;
    void setMicMonitor(bool on, float level) override;
    void setMicEchoCancellation(bool on, const std::string& speakers) override;
    [[nodiscard]] bool micEchoCancellationActive() const override { return false; }
    [[nodiscard]] bool micEchoCancellationSupported() const override { return false; }
    [[nodiscard]] std::string micEchoReference() const override { return {}; }
    [[nodiscard]] std::vector<AudioDevice> micEchoOutputs() override { return outputDevices(); }
    [[nodiscard]] std::string micDefaultOutput() const override;
    [[nodiscard]] float micLatencyMs() const override;

    // --- IAudioDevices ---
    [[nodiscard]] std::vector<AudioDevice> outputDevices() override;
    [[nodiscard]] std::uint64_t devicesRevision() const override;
    [[nodiscard]] DeviceCodecs deviceCodecs(std::uint32_t) override { return {}; }
    bool setDeviceProfile(std::uint32_t, std::uint32_t) override { return false; }
    [[nodiscard]] float deviceVolume(std::uint32_t nodeId) override;
    void setDeviceVolume(std::uint32_t nodeId, float volume) override;

    // --- IDirectRouting ---
    void setProcessingDevice(const std::string& deviceName) override;
    [[nodiscard]] std::string processingDevice() const override;
    [[nodiscard]] bool processingActive() const override;
    [[nodiscard]] std::string processingDeviceInUse() const override;
    [[nodiscard]] std::string processingProblem() const override;
    [[nodiscard]] std::vector<std::string> processingPending() const override;
    void resetApplicationOutputs() override;
    void setMicOutputDevice(const std::string& deviceName) override;
    [[nodiscard]] std::string micOutputDevice() const override;

    // Which input the microphone captures: the chosen one while connected, else the
    // system default — unless that is Bluetooth, which capturing would force from
    // its music profile into its headset profile. "" = nothing. Same rule as Linux.
    // The output automatic processing runs through: one nobody is listening to.
    // Never the default output, a Bluetooth device, or anything in `excluded` (the
    // channels' and the microphone's outputs) or `busy` (something else plays there).
    // `previous` is kept while it still qualifies, so a hotplug elsewhere does not
    // move every application; otherwise HDMI, then S/PDIF, virtual devices, analog,
    // USB. "" when nothing qualifies.
    [[nodiscard]] static std::string pickProcessingDevice(const std::vector<AudioDevice>& outputs,
                                                          const std::string& defaultOutput,
                                                          const std::vector<std::string>& excluded,
                                                          const std::vector<std::string>& busy,
                                                          const std::string& previous);

    [[nodiscard]] static std::string resolveMicTarget(const std::string& chosen,
                                                      const std::string& systemDefault,
                                                      const std::vector<MicInputDevice>& connected);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sonar::audio
