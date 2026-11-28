#include "audio/win/WasapiStream.h"

#include <windows.h>

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <vector>

#include "audio/win/WinUtil.h"
#include "core/Log.h"

namespace sonar::audio::win {

using Microsoft::WRL::ComPtr;

namespace {

// Render: three engine periods. Enough that a busy UI thread never starves the
// output; little enough that a fader still feels immediate.
constexpr REFERENCE_TIME kRenderBuffer = 300000;  // 30 ms, in 100 ns units
// Capture: generous, because only the read side's wake-up latency matters and a
// short buffer overflows when the thread is late once.
constexpr REFERENCE_TIME kCaptureBuffer = 1000000;  // 100 ms

WAVEFORMATEX floatFormat(int channels) {
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wf.nChannels = static_cast<WORD>(channels);
    wf.nSamplesPerSec = WasapiStream::kSampleRate;
    wf.wBitsPerSample = 32;
    wf.nBlockAlign = static_cast<WORD>(channels * sizeof(float));
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;
    return wf;
}

// ActivateAudioInterfaceAsync reports through a COM callback; this turns it back
// into a blocking call. Free-threaded (FtmBase), as the API requires.
class ActivationHandler
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Microsoft::WRL::FtmBase,
          IActivateAudioInterfaceCompletionHandler> {
public:
    ActivationHandler() : done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~ActivationHandler() override {
        if (done_ != nullptr) CloseHandle(done_);
    }

    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* operation) override {
        HRESULT activateResult = E_FAIL;
        ComPtr<IUnknown> unknown;
        result_ = operation->GetActivateResult(&activateResult, &unknown);
        if (SUCCEEDED(result_)) result_ = activateResult;
        if (SUCCEEDED(result_)) result_ = unknown.As(&client_);
        SetEvent(done_);
        return S_OK;
    }

    HRESULT wait(ComPtr<IAudioClient>& client) {
        if (WaitForSingleObject(done_, 5000) != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        client = client_;
        return result_;
    }

private:
    HANDLE done_;
    HRESULT result_ = E_FAIL;
    ComPtr<IAudioClient> client_;
};

HRESULT activateProcessLoopback(std::uint32_t processId, ComPtr<IAudioClient>& client) {
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = processId;
    params.ProcessLoopbackParams.ProcessLoopbackMode =
        PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT activation{};
    activation.vt = VT_BLOB;
    activation.blob.cbSize = sizeof(params);
    activation.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    auto handler = Microsoft::WRL::Make<ActivationHandler>();
    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    const HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                                                   __uuidof(IAudioClient), &activation,
                                                   handler.Get(), &operation);
    if (FAILED(hr)) return hr;
    return handler->wait(client);
}

HRESULT activateEndpoint(const std::wstring& deviceId, EDataFlow flow,
                         ComPtr<IAudioClient>& client) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(&enumerator));
    if (FAILED(hr)) return hr;
    ComPtr<IMMDevice> device;
    hr = deviceId.empty() ? enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device)
                          : enumerator->GetDevice(deviceId.c_str(), &device);
    if (FAILED(hr)) return hr;
    return device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(client.GetAddressOf()));
}

}  // namespace

WasapiStream::~WasapiStream() { close(); }

bool WasapiStream::openRender(const std::wstring& deviceId, int channels, Callback callback) {
    return open(Kind::Render, deviceId, 0, channels, std::move(callback));
}

bool WasapiStream::openCapture(const std::wstring& deviceId, int channels, Callback callback) {
    return open(Kind::Capture, deviceId, 0, channels, std::move(callback));
}

bool WasapiStream::openProcessLoopback(std::uint32_t processId, Callback callback) {
    return open(Kind::ProcessLoopback, {}, processId, 2, std::move(callback));
}

bool WasapiStream::open(Kind kind, const std::wstring& deviceId, std::uint32_t processId,
                        int channels, Callback callback) {
    close();
    failed_.store(false, std::memory_order_release);
    callback_ = std::move(callback);
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEvent_ == nullptr || started == nullptr) {
        if (started != nullptr) CloseHandle(started);
        close();
        return false;
    }
    bool ok = false;
    thread_ = std::thread(&WasapiStream::run, this, kind, deviceId, processId, channels,
                          static_cast<void*>(started), &ok);
    WaitForSingleObject(started, INFINITE);  // the thread always signals, ok or not
    CloseHandle(started);
    if (!ok) close();
    return ok;
}

void WasapiStream::close() {
    if (stopEvent_ != nullptr) SetEvent(static_cast<HANDLE>(stopEvent_));
    if (thread_.joinable()) thread_.join();
    if (stopEvent_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(stopEvent_));
        stopEvent_ = nullptr;
    }
}

void WasapiStream::run(Kind kind, std::wstring deviceId, std::uint32_t processId, int channels,
                       void* startedEvent, bool* startedOk) {
    const HRESULT comInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);

    // Everything below may bail out; this reports the outcome exactly once.
    bool reported = false;
    const auto report = [&](bool ok) {
        if (reported) return;
        reported = true;
        *startedOk = ok;
        SetEvent(static_cast<HANDLE>(startedEvent));  // `startedOk` is dead after this
    };

    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    ComPtr<IAudioCaptureClient> capture;
    std::vector<float> scratch;
    UINT32 bufferFrames = 0;

    HRESULT hr = ready != nullptr ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    if (SUCCEEDED(hr)) {
        hr = kind == Kind::ProcessLoopback
                 ? activateProcessLoopback(processId, client)
                 : activateEndpoint(deviceId, kind == Kind::Render ? eRender : eCapture, client);
    }
    if (SUCCEEDED(hr)) {
        const WAVEFORMATEX format = floatFormat(channels);
        DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
        if (kind == Kind::ProcessLoopback) {
            // The loopback client is virtual and takes the format as given.
            flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
        } else {
            flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        }
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags,
                                kind == Kind::Render ? kRenderBuffer : kCaptureBuffer, 0, &format,
                                nullptr);
    }
    if (SUCCEEDED(hr)) hr = client->SetEventHandle(ready);
    if (SUCCEEDED(hr) && kind == Kind::Render) {
        hr = client->GetBufferSize(&bufferFrames);
        if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&render));
        // Start from a full buffer of silence, so the first callback is not already late.
        BYTE* data = nullptr;
        if (SUCCEEDED(hr)) hr = render->GetBuffer(bufferFrames, &data);
        if (SUCCEEDED(hr)) hr = render->ReleaseBuffer(bufferFrames, AUDCLNT_BUFFERFLAGS_SILENT);
    } else if (SUCCEEDED(hr)) {
        hr = client->GetService(IID_PPV_ARGS(&capture));
    }
    if (SUCCEEDED(hr)) hr = client->Start();

    if (FAILED(hr)) {
        log::warn("WASAPI: could not open a {} stream ({})",
                  kind == Kind::Render    ? "playback"
                  : kind == Kind::Capture ? "capture"
                                          : "application capture",
                  hresultText(hr));
        report(false);
    } else {
        report(true);
        const HANDLE waits[2] = {static_cast<HANDLE>(stopEvent_), ready};
        const std::size_t stride = static_cast<std::size_t>(channels);
        for (;;) {
            const DWORD woke = WaitForMultipleObjects(2, waits, FALSE, 500);
            if (woke == WAIT_OBJECT_0) break;
            if (woke == WAIT_FAILED) {
                hr = HRESULT_FROM_WIN32(GetLastError());
                break;
            }
            // A timeout is a device that stopped asking; checking costs nothing, and
            // a stream that has really gone reports it below.
            if (kind == Kind::Render) {
                UINT32 padding = 0;
                hr = client->GetCurrentPadding(&padding);
                if (FAILED(hr)) break;
                const UINT32 frames = bufferFrames - padding;
                if (frames == 0) continue;
                BYTE* data = nullptr;
                hr = render->GetBuffer(frames, &data);
                if (FAILED(hr)) break;
                callback_(reinterpret_cast<float*>(data), frames);
                hr = render->ReleaseBuffer(frames, 0);
                if (FAILED(hr)) break;
            } else {
                UINT32 packet = 0;
                while (SUCCEEDED(hr = capture->GetNextPacketSize(&packet)) && packet > 0) {
                    BYTE* data = nullptr;
                    UINT32 frames = 0;
                    DWORD flags = 0;
                    hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                    if (FAILED(hr)) break;
                    const std::size_t count = static_cast<std::size_t>(frames) * stride;
                    // Grows to the largest packet once, then never allocates again.
                    if (scratch.size() < count) scratch.resize(count);
                    if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr) {
                        std::fill_n(scratch.begin(), count, 0.0f);
                    } else {
                        std::copy_n(reinterpret_cast<const float*>(data), count, scratch.begin());
                    }
                    hr = capture->ReleaseBuffer(frames);
                    if (FAILED(hr)) break;
                    callback_(scratch.data(), frames);
                }
                if (FAILED(hr)) break;
            }
        }
        client->Stop();
        if (FAILED(hr)) {
            log::warn("WASAPI: stream stopped ({})", hresultText(hr));
            failed_.store(true, std::memory_order_release);
        }
    }

    render.Reset();
    capture.Reset();
    client.Reset();
    if (ready != nullptr) CloseHandle(ready);
    if (mmcss != nullptr) AvRevertMmThreadCharacteristics(mmcss);
    if (SUCCEEDED(comInit)) CoUninitialize();
}

}  // namespace sonar::audio::win
