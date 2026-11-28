#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

namespace sonar::audio::win {

// One shared-mode WASAPI stream on its own thread (registered with MMCSS as "Pro
// Audio"). Always 48 kHz float with the channel count asked for, which is what the
// chains are built for: Windows converts to and from the device's own format, the
// way PipeWire resamples for the Linux build.
//
// The callback runs on that thread. A render stream fills `frames` interleaved
// frames; a capture stream receives them, in a buffer it may process in place
// (silence the engine flags arrives as zeros).
class WasapiStream {
public:
    using Callback = std::function<void(float* data, std::uint32_t frames)>;
    static constexpr std::uint32_t kSampleRate = 48000;

    WasapiStream() = default;
    ~WasapiStream();

    WasapiStream(const WasapiStream&) = delete;
    WasapiStream& operator=(const WasapiStream&) = delete;

    // `deviceId` is an endpoint id (IMMDevice::GetId); empty means the default device.
    // Each returns once the stream is running, or false with nothing left behind.
    bool openRender(const std::wstring& deviceId, int channels, Callback callback);
    bool openCapture(const std::wstring& deviceId, int channels, Callback callback);
    // Everything one process and its children play, wherever they play it — the
    // application loopback of Windows 10 2004 and later. Stereo. Taps the stream
    // after the application's own session volume, which is why the backend leaves
    // that at unity for anything it processes.
    bool openProcessLoopback(std::uint32_t processId, Callback callback);

    // Stops and joins the thread. Safe to call twice.
    void close();

    [[nodiscard]] bool isOpen() const { return thread_.joinable(); }
    // The thread stopped on its own: the device was unplugged, disabled or reset.
    // The owner closes and reopens.
    [[nodiscard]] bool failed() const { return failed_.load(std::memory_order_acquire); }

private:
    enum class Kind { Render, Capture, ProcessLoopback };

    bool open(Kind kind, const std::wstring& deviceId, std::uint32_t processId, int channels,
              Callback callback);
    void run(Kind kind, std::wstring deviceId, std::uint32_t processId, int channels,
             void* startedEvent, bool* startedOk);

    std::thread thread_;
    void* stopEvent_ = nullptr;  // HANDLE, kept out of this header
    std::atomic<bool> failed_{false};
    Callback callback_;
};

}  // namespace sonar::audio::win
