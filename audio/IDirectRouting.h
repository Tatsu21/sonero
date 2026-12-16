#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace sonar::audio {

// Choices that exist only where Sonero talks to the hardware directly instead of
// owning devices in an audio server — Windows, without a driver of its own. There
// is no virtual output for applications to play into and no virtual microphone for
// them to record from, so where the audio goes is the user's call:
//
//  - Processing device: an output nobody listens to (a spare HDMI or S/PDIF jack, or
//    a third-party virtual cable), chosen automatically unless the user picks one.
//    Applications are moved onto it, each channel
//    captures its own applications from there, runs its full chain — equalizer,
//    harmonic bass, limiter — and plays the result on the real output. Without one,
//    a channel controls its applications' own volume, mute and balance, and the
//    equalizer has nothing to run on.
//
//  - Microphone output: where the processed voice is played, typically the input
//    end of a virtual cable whose other end applications record from. Without one,
//    the chain still runs for its meters and for "hear myself".
//
// Device names are the identifiers IAudioDevices reports (AudioDevice::name).
class IDirectRouting {
public:
    virtual ~IDirectRouting() = default;

    // What setProcessingDevice() takes to let the backend pick a free output itself.
    static constexpr std::string_view kAutomatic = "auto";

    // kAutomatic, a device name, or "" to turn processing off.
    virtual void setProcessingDevice(const std::string& deviceName) = 0;
    [[nodiscard]] virtual std::string processingDevice() const = 0;
    // True while a processing device is chosen, present and usable.
    [[nodiscard]] virtual bool processingActive() const = 0;
    // The device processing runs through right now — the automatic pick, or the chosen
    // one; "" while processing is not active.
    [[nodiscard]] virtual std::string processingDeviceInUse() const = 0;
    // Why a chosen device is not being used; empty while it is, or while none is chosen.
    [[nodiscard]] virtual std::string processingProblem() const = 0;
    // Applications that still play outside the processing device a few seconds after
    // being moved: started before processing, they move when they next open their
    // sound — or never, if they picked their own output. Display names.
    [[nodiscard]] virtual std::vector<std::string> processingPending() const = 0;

    // Windows remembers an application's output by executable, so one that was moved and
    // is not running when Sonero stops keeps that output until it next runs alongside
    // Sonero. This puts every application back on the default output now — Windows' own
    // reset, which also forgets outputs the user chose per application in Settings.
    virtual void resetApplicationOutputs() = 0;

    // "" plays the processed microphone nowhere.
    virtual void setMicOutputDevice(const std::string& deviceName) = 0;
    [[nodiscard]] virtual std::string micOutputDevice() const = 0;
};

}  // namespace sonar::audio
