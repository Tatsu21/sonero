// End-to-end check of the Windows channel chain on real hardware. Not part of
// ctest: it moves an application, plays a tone and needs a free output.
//
//   WasapiLiveDiagnostic [processing-device-substring]
//
// It starts a copy of itself that plays a 1 kHz tone through the wave mapper (the
// default output, as an ordinary application would), routes that process to the
// Media channel, and measures the Media channel's output with the equalizer flat
// and with the 1 kHz band cut. Every step prints what it observed.

#include <windows.h>

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <ksmedia.h>
#include <tlhelp32.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "audio/win/WasapiManager.h"
#include "dsp/Equalizer.h"

using namespace sonar;
using namespace std::chrono_literals;

namespace {

constexpr const char* kToneArg = "--tone";

// The child: a 1 kHz sine at -12 dBFS through the wave mapper, until killed.
int playTone() {
    constexpr int kRate = 48000;
    constexpr int kFrames = kRate / 10;  // 100 ms per buffer
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = kRate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = kRate * 4;
    HWAVEOUT out = nullptr;
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (waveOutOpen(&out, WAVE_MAPPER, &wf, reinterpret_cast<DWORD_PTR>(done), 0,
                    CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        std::fprintf(stderr, "tone: waveOutOpen failed\n");
        return 1;
    }
    std::vector<std::vector<short>> data(4, std::vector<short>(kFrames * 2));
    std::vector<WAVEHDR> headers(4);
    double phase = 0.0;
    const auto fill = [&](std::vector<short>& buf) {
        for (int i = 0; i < kFrames; ++i) {
            const auto v = static_cast<short>(std::sin(phase) * 0.25 * 32767.0);
            buf[i * 2] = v;
            buf[i * 2 + 1] = v;
            phase += 2.0 * 3.14159265358979 * 1000.0 / kRate;
        }
    };
    for (int b = 0; b < 4; ++b) {
        fill(data[b]);
        headers[b] = {};
        headers[b].lpData = reinterpret_cast<LPSTR>(data[b].data());
        headers[b].dwBufferLength = kFrames * 4;
        waveOutPrepareHeader(out, &headers[b], sizeof(WAVEHDR));
        waveOutWrite(out, &headers[b], sizeof(WAVEHDR));
    }
    for (;;) {
        WaitForSingleObject(done, 200);
        for (int b = 0; b < 4; ++b) {
            if ((headers[b].dwFlags & WHDR_DONE) == 0) continue;
            fill(data[b]);
            headers[b].dwFlags &= ~WHDR_DONE;
            waveOutWrite(out, &headers[b], sizeof(WAVEHDR));
        }
    }
}

// Where a process's audio sessions are, as Windows reports them.
void printSessions(DWORD pid) {
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&en)))) {
        return;
    }
    IMMDeviceCollection* devices = nullptr;
    en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices);
    UINT n = 0;
    devices->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        IMMDevice* dev = nullptr;
        devices->Item(i, &dev);
        LPWSTR id = nullptr;
        dev->GetId(&id);
        IAudioSessionManager2* mgr = nullptr;
        IAudioSessionEnumerator* list = nullptr;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(&mgr))) &&
            SUCCEEDED(mgr->GetSessionEnumerator(&list))) {
            int count = 0;
            list->GetCount(&count);
            for (int j = 0; j < count; ++j) {
                IAudioSessionControl* c = nullptr;
                IAudioSessionControl2* c2 = nullptr;
                list->GetSession(j, &c);
                c->QueryInterface(IID_PPV_ARGS(&c2));
                DWORD p = 0;
                AudioSessionState st = AudioSessionStateExpired;
                c2->GetProcessId(&p);
                c2->GetState(&st);
                if (p == pid) {
                    float vol = -1.0f;
                    ISimpleAudioVolume* sv = nullptr;
                    if (SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&sv)))) {
                        sv->GetMasterVolume(&vol);
                        sv->Release();
                    }
                    float endpoint = -1.0f;
                    IAudioEndpointVolume* ev = nullptr;
                    if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL,
                                                nullptr, reinterpret_cast<void**>(&ev)))) {
                        ev->GetMasterVolumeLevelScalar(&endpoint);
                        ev->Release();
                    }
                    std::printf("    session on %ls: %s, session volume %.2f, device volume %.2f\n",
                                id,
                                st == AudioSessionStateActive     ? "ACTIVE"
                                : st == AudioSessionStateInactive ? "inactive"
                                                                  : "expired",
                                vol, endpoint);
                }
                c2->Release();
                c->Release();
            }
            list->Release();
        }
        if (mgr) mgr->Release();
        CoTaskMemFree(id);
        dev->Release();
    }
    devices->Release();
    en->Release();
}

bool soneroRunning() {
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
        if (_wcsicmp(e.szExeFile, L"Sonero.exe") == 0) found = true;
    }
    CloseHandle(snap);
    return found;
}

template <typename Pred>
bool waitFor(Pred pred, std::chrono::milliseconds timeout) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(50ms);
    }
    return pred();
}

// Highest channel peak seen over `span`, polled as the mixer does.
float measure(audio::WasapiManager& m, std::chrono::milliseconds span) {
    (void)m.channelLevel(audio::ChannelId::Media);  // clear the hold
    float peak = 0.0f;
    const auto end = std::chrono::steady_clock::now() + span;
    while (std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(33ms);
        const auto l = m.channelLevel(audio::ChannelId::Media);
        peak = std::max({peak, l.peakLeft, l.peakRight});
    }
    return peak;
}

// What an output really plays, read back through endpoint loopback: the peak of
// its mix over `span`, in the device's own mix format (float in shared mode).
float heardOn(const std::string& endpointUtf8, std::chrono::milliseconds span) {
    const std::wstring id(endpointUtf8.begin(), endpointUtf8.end());
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    IAudioCaptureClient* cap = nullptr;
    WAVEFORMATEX* fmt = nullptr;
    float peak = -1.0f;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   IID_PPV_ARGS(&en))) &&
        SUCCEEDED(en->GetDevice(id.c_str(), &dev)) &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(&client))) &&
        SUCCEEDED(client->GetMixFormat(&fmt)) &&
        SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                     2000000, 0, fmt, nullptr)) &&
        SUCCEEDED(client->GetService(IID_PPV_ARGS(&cap))) && SUCCEEDED(client->Start())) {
        // Goertzel at 1 kHz on the first channel: the tone's own amplitude, whatever
        // else the output is playing.
        static bool printed = false;
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
        const bool isFloat = fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                             (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                              ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
        if (!printed) {
            std::printf("    (mix format: %lu Hz, %u ch, %u bit, float=%d)\n", fmt->nSamplesPerSec,
                        fmt->nChannels, fmt->wBitsPerSample, isFloat);
            printed = true;
        }
        const double w = 2.0 * 3.14159265358979 * 1000.0 / fmt->nSamplesPerSec;
        const double coeff = 2.0 * std::cos(w);
        double s1 = 0.0, s2 = 0.0;
        std::size_t n = 0;
        const auto end = std::chrono::steady_clock::now() + span;
        while (std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(10ms);
            UINT32 packet = 0;
            while (SUCCEEDED(cap->GetNextPacketSize(&packet)) && packet > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                const auto* f = reinterpret_cast<const float*>(data);
                for (UINT32 i = 0; i < frames; ++i) {
                    const double x = (silent || !isFloat) ? 0.0 : f[i * fmt->nChannels];
                    const double s0 = x + coeff * s1 - s2;
                    s2 = s1;
                    s1 = s0;
                    ++n;
                }
                cap->ReleaseBuffer(frames);
            }
        }
        if (n > 0) {
            const double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
            peak = static_cast<float>(2.0 * std::sqrt(std::max(power, 0.0)) / n);
        } else {
            peak = 0.0f;
        }
        client->Stop();
    }
    if (cap) cap->Release();
    if (fmt) CoTaskMemFree(fmt);
    if (client) client->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    return peak;
}

// The 1 kHz amplitude of what an application loopback client hears over `span`:
// "every process but `pid`" (what a screen share does to leave the sharing app
// out) or "only `pid`'s tree". -1 when Windows refuses the client.
class LoopbackDone
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Microsoft::WRL::FtmBase,
          IActivateAudioInterfaceCompletionHandler> {
public:
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT result = E_FAIL;
    IAudioClient* client = nullptr;
    ~LoopbackDone() override { CloseHandle(done); }
    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* op) override {
        HRESULT hr = E_FAIL;
        IUnknown* unk = nullptr;
        result = op->GetActivateResult(&hr, &unk);
        if (SUCCEEDED(result)) result = hr;
        if (SUCCEEDED(result)) result = unk->QueryInterface(IID_PPV_ARGS(&client));
        if (unk) unk->Release();
        SetEvent(done);
        return S_OK;
    }
};

float heardByProcessLoopback(DWORD pid, bool exclude, std::chrono::milliseconds span) {
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode =
        exclude ? PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE
                : PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT activation{};
    activation.vt = VT_BLOB;
    activation.blob.cbSize = sizeof(params);
    activation.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
    auto handler = Microsoft::WRL::Make<LoopbackDone>();
    IActivateAudioInterfaceAsyncOperation* op = nullptr;
    if (FAILED(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                                           __uuidof(IAudioClient), &activation, handler.Get(),
                                           &op)) ||
        WaitForSingleObject(handler->done, 5000) != WAIT_OBJECT_0 || FAILED(handler->result)) {
        if (op) op->Release();
        return -1.0f;
    }
    op->Release();
    IAudioClient* client = handler->client;
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 48000;
    wf.wBitsPerSample = 32;
    wf.nBlockAlign = 8;
    wf.nAvgBytesPerSec = 48000 * 8;
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    IAudioCaptureClient* cap = nullptr;
    float amp = -1.0f;
    if (SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                     AUDCLNT_STREAMFLAGS_LOOPBACK |
                                         AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                     1000000, 0, &wf, nullptr)) &&
        SUCCEEDED(client->SetEventHandle(ready)) &&
        SUCCEEDED(client->GetService(IID_PPV_ARGS(&cap))) && SUCCEEDED(client->Start())) {
        const double coeff = 2.0 * std::cos(2.0 * 3.14159265358979 * 1000.0 / 48000.0);
        double s1 = 0.0, s2 = 0.0;
        std::size_t n = 0;
        const auto end = std::chrono::steady_clock::now() + span;
        while (std::chrono::steady_clock::now() < end) {
            WaitForSingleObject(ready, 100);
            UINT32 packet = 0;
            while (SUCCEEDED(cap->GetNextPacketSize(&packet)) && packet > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                const auto* f = reinterpret_cast<const float*>(data);
                for (UINT32 i = 0; i < frames; ++i) {
                    const double s0 = (silent ? 0.0 : f[i * 2]) + coeff * s1 - s2;
                    s2 = s1;
                    s1 = s0;
                    ++n;
                }
                cap->ReleaseBuffer(frames);
            }
        }
        client->Stop();
        const double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
        amp = n > 0 ? static_cast<float>(2.0 * std::sqrt(std::max(power, 0.0)) / n) : 0.0f;
    }
    if (cap) cap->Release();
    CloseHandle(ready);
    client->Release();
    return amp;
}

float db(float v) { return 20.0f * std::log10(std::max(v, 1e-6f)); }

dsp::EqSettings eqWith(float gainAt1k, float gainElsewhere) {
    dsp::EqSettings eq;
    eq.enabled = true;
    dsp::resetBands(eq, dsp::BandCount::Bands10);
    eq.preset = dsp::EqPreset::Custom;
    for (auto& b : eq.bands) b.gainDb = b.frequency == 1000.0f ? gainAt1k : gainElsewhere;
    return eq;
}

int fail(const char* why) {
    std::printf("\nRESULT: FAIL - %s\n", why);
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], kToneArg) == 0) return playTone();
    const std::string wanted = argc > 1 ? argv[1] : "DELL";

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (soneroRunning()) {
        return fail("Sonero.exe is running; close it first, or both will route the same "
                    "processes");
    }

    audio::WasapiManager m;
    if (!m.initialize()) return fail("backend unavailable");
    const std::string defaultOut = m.micDefaultOutput();
    std::printf("Default output: %s\n", defaultOut.c_str());
    std::string processing;
    for (const auto& d : m.outputDevices()) {
        const bool isDefault = d.name == defaultOut;
        std::printf("  output %-50s %s%s\n", d.description.c_str(), d.name.c_str(),
                    isDefault ? "  [default]" : "");
        if (!isDefault && processing.empty() && d.description.find(wanted) != std::string::npos) {
            processing = d.name;
        }
    }

    // 1. The default output as processing device: must be refused, with a reason.
    std::printf("\n[1] processing device = default output\n");
    m.setProcessingDevice(defaultOut);
    waitFor([&] { return !m.processingProblem().empty(); }, 3s);
    std::printf("    active=%d problem=\"%s\"\n", m.processingActive(),
                m.processingProblem().c_str());

    if (processing.empty()) return fail("no non-default output matches the name given");

    // 2. The tone, as an ordinary application.
    std::printf("\n[2] starting the tone process\n");
    // From a copy under another name: Windows keeps an application's output by
    // executable, so moving a tone that shares this file would move this process too.
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    std::string tone = self;
    tone = tone.substr(0, tone.find_last_of("\\/") + 1) + "SoneroTestTone" +
           std::to_string(GetTickCount64() % 100000) + ".exe";
    CopyFileA(self, tone.c_str(), FALSE);
    std::string cmd = "\"" + tone + "\" " + kToneArg;
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &pi)) {
        return fail("could not start the tone process");
    }
    const auto killTone = [&] {
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    };
    std::uint32_t appId = 0;
    waitFor([&] {
        for (const auto& a : m.applications()) {
            if (a.name.find("SoneroTestTone") != std::string::npos) appId = a.id;
        }
        return appId != 0;
    }, 5s);
    std::printf("    tone pid=%lu app id=%u\n", pi.dwProcessId, appId);
    printSessions(pi.dwProcessId);
    const float direct = heardOn(defaultOut, 1000ms);
    std::printf("    baseline, tone straight to the default output: 1 kHz at %.1f dBFS\n",
                db(direct));
    if (appId == 0) {
        killTone();
        return fail("the tone's session never showed up");
    }

    // 3. Route it to Media, with processing on a free output.
    std::printf("\n[3] Media <- tone, processing device = automatic\n");
    m.assign(appId, audio::ChannelId::Media);
    m.setChannelOutput(audio::ChannelId::Media, "");
    m.setChannelVolume(audio::ChannelId::Media, 1.0f);
    m.applyEqualizer(audio::ChannelId::Media, eqWith(0.0f, 0.0f));
    m.setProcessingDevice(std::string(audio::IDirectRouting::kAutomatic));
    const bool active = waitFor([&] { return m.processingActive(); }, 5s);
    std::printf("    active=%d problem=\"%s\"\n", m.processingActive(),
                m.processingProblem().c_str());
    if (!active) {
        killTone();
        return fail("processing did not become active");
    }
    std::this_thread::sleep_for(3s);
    std::printf("    picked: %s%s\n", m.processingDeviceInUse().c_str(),
                m.processingDeviceInUse() == processing ? "  (the expected one)" : "");
    std::printf("    3 s after the move:\n");
    printSessions(pi.dwProcessId);
    waitFor([&] { return !m.processingPending().empty(); }, 2s);
    std::printf("    reported as not processed yet:");
    for (const auto& name : m.processingPending()) std::printf(" '%s'", name.c_str());
    std::printf("\n");

    // 3b. A tone started after the move: does a new stream follow it?
    std::printf("\n[3b] restarting the tone after the move\n");
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 2000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &pi)) {
        return fail("could not restart the tone process");
    }
    std::this_thread::sleep_for(3s);
    std::printf("    tone pid=%lu\n", pi.dwProcessId);
    printSessions(pi.dwProcessId);
    const bool flowing = waitFor([&] { return measure(m, 300ms) > 0.01f; }, 8s);
    if (!flowing) {
        killTone();
        m.shutdown();
        return fail("processing is active, but no audio reaches the Media channel's chain");
    }

    // 4. The equalizer, measured three ways: the channel meter the UI draws, what the
    // Media channel's output (the default) really plays, and what the processing
    // device plays.
    struct Case {
        const char* name;
        float at1k;
        float rest;
    };
    const Case cases[] = {{"EQ flat          ", 0.0f, 0.0f},
                          {"1 kHz -12, rest 0", -12.0f, 0.0f},
                          {"every band +12   ", 12.0f, 12.0f},
                          {"1 kHz 0, rest -12", 0.0f, -12.0f}};
    std::printf("\n[4] 1 kHz tone, dBFS: meter peak | 1 kHz heard on Media output | 1 kHz on processing device\n");
    float flat = 0.0f;
    float cut = 0.0f;
    for (const Case& c : cases) {
        m.applyEqualizer(audio::ChannelId::Media, eqWith(c.at1k, c.rest));
        std::this_thread::sleep_for(400ms);
        const float meter = measure(m, 1000ms);
        const float heard = heardOn(defaultOut, 1000ms);
        const float sink = heardOn(m.processingDeviceInUse(), 1000ms);
        std::printf("    %s  %6.1f | %6.1f | %6.1f\n", c.name, db(meter), db(heard), db(sink));
        if (c.at1k == 0.0f && c.rest == 0.0f) flat = heard;
        if (c.at1k < 0.0f) cut = heard;
    }

    std::printf("\n    this process (the channel engines):\n");
    printSessions(GetCurrentProcessId());
    std::printf("    loss through Sonero, EQ flat: %+.1f dB\n", db(flat) - db(direct));

    // 5. What a screen share hears. Discord, Teams and OBS's "application audio"
    // capture everything but their own process tree with application loopback. Here
    // the tone stands in for the call app: excluding it should leave no 1 kHz at all.
    m.applyEqualizer(audio::ChannelId::Media, eqWith(-12.0f, 0.0f));  // tells the copies apart
    std::this_thread::sleep_for(400ms);
    std::printf("\n[5] application loopback, 1 kHz dBFS (Media EQ: 1 kHz -12, so Sonero's copy "
                "is 12 dB under the raw one)\n");
    const float onlyTone = heardByProcessLoopback(pi.dwProcessId, false, 1000ms);
    const float onlySonero = heardByProcessLoopback(GetCurrentProcessId(), false, 1000ms);
    const float allButTone = heardByProcessLoopback(pi.dwProcessId, true, 1000ms);
    const float allButSonero = heardByProcessLoopback(GetCurrentProcessId(), true, 1000ms);
    std::printf("    only the tone app            %6.1f\n", db(onlyTone));
    std::printf("    only Sonero's engines        %6.1f\n", db(onlySonero));
    std::printf("    everything but the tone app  %6.1f   <- a share by the app itself\n",
                db(allButTone));
    std::printf("    everything but Sonero        %6.1f\n", db(allButSonero));

    // The backend first, so it puts the tone back while it still runs.
    m.shutdown();
    killTone();
    DeleteFileA(tone.c_str());

    if (db(cut) - db(flat) > -6.0f) return fail("cutting the 1 kHz band did not lower a 1 kHz tone");
    std::printf("\nRESULT: PASS - the equalizer acts on audio routed through a channel\n");
    return 0;
}
