#include "audio/win/WasapiManager.h"

#include <windows.h>

#include <initguid.h>  // must precede the headers whose property keys this file reads

#include <mmdeviceapi.h>  // first: brings DEFINE_PROPERTYKEY for the key headers below

#include <audioclient.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <inspectable.h>
#include <knownfolders.h>
#include <roapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <winstring.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "audio/win/WinChannel.h"
#include "audio/win/WinMic.h"
#include "audio/win/WinUtil.h"
#include "core/Log.h"

namespace sonar::audio {

using Microsoft::WRL::ComPtr;
using win::toUtf8;
using win::toWide;

namespace {

// --- The per-application output API ---------------------------------------------
// Windows.Media.Internal.AudioPolicyConfig is what Settings > Sound > Volume mixer
// uses to give an application its own output. It is not documented; this is the
// layout EarTrumpet and others have relied on since Windows 10 1803. Two interface
// ids share it — Windows 10 21H2 changed the id, not the methods. Only the last
// three methods are called; the rest are placeholders that keep the slots right.
#define SONERO_POLICY_FACTORY_BODY                                                       \
    virtual HRESULT STDMETHODCALLTYPE reserved1() = 0;                                   \
    virtual HRESULT STDMETHODCALLTYPE reserved2() = 0;                                   \
    virtual HRESULT STDMETHODCALLTYPE reserved3() = 0;                                   \
    virtual HRESULT STDMETHODCALLTYPE reserved4() = 0;                                   \
    virtual HRESULT STDMETHODCALLTYPE reserved5() = 0;                                   \
    virtual HRESULT STDMETHODCALLTYPE reserved6() = 0;                                   \
    virtual HRESULT STDMETHODCALLTYPE reserved7() = 0;                                   \
    virtual HRESULT STDMETHODCALLTYPE reserved8() = 0;                                   \
    virtual HRESULT STDMETHODCALLTYPE reserved9() = 0;                                   \
    virtual HRESULT STDMETHODCALLTYPE reserved10() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE reserved11() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE reserved12() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE reserved13() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE reserved14() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE reserved15() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE reserved16() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE reserved17() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE reserved18() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE reserved19() = 0;                                  \
    virtual HRESULT STDMETHODCALLTYPE SetPersistedDefaultAudioEndpoint(                  \
        UINT processId, EDataFlow flow, ERole role, HSTRING deviceId) = 0;               \
    virtual HRESULT STDMETHODCALLTYPE GetPersistedDefaultAudioEndpoint(                  \
        UINT processId, EDataFlow flow, ERole role, HSTRING * deviceId) = 0;             \
    virtual HRESULT STDMETHODCALLTYPE ClearAllPersistedApplicationDefaultEndpoints() = 0;

MIDL_INTERFACE("ab3d4648-e242-459f-b02f-541c70306324")
IAudioPolicyConfigFactory : public IInspectable{SONERO_POLICY_FACTORY_BODY};
MIDL_INTERFACE("2a59116d-6c4f-45e0-a74f-707e3fef9258")
IAudioPolicyConfigFactoryDownlevel : public IInspectable{SONERO_POLICY_FACTORY_BODY};
#undef SONERO_POLICY_FACTORY_BODY

// Both layouts are the same, so either is called through this one type.
using PolicyFactory = IAudioPolicyConfigFactory;

// The device id form this API takes: the endpoint id wrapped as an interface path.
std::wstring policyDeviceId(const std::wstring& endpointId) {
    return LR"(\\?\SWD#MMDEVAPI#)" + endpointId + L"#{e6327cad-dcec-4949-ae8a-991e976a79d2}";
}

// {A45C254E-DF1C-4EFD-8020-67D146A850E0},24 — DEVPKEY_Device_EnumeratorName, which
// endpoints carry from their device: "USB", "HDAUDIO", "BTHENUM", ...
const PROPERTYKEY kEnumeratorName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 24};

// Application loopback arrived with build 20348 (Windows 11, Server 2022).
constexpr DWORD kLoopbackBuild = 20348;

constexpr auto kChannelCount = kAllChannels.size();

std::uint32_t windowsBuild() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto rtlGetVersion =
        ntdll != nullptr
            ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"))
            : nullptr;
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (rtlGetVersion == nullptr || rtlGetVersion(&info) != 0) return 0;
    return info.dwBuildNumber;
}

std::wstring stringProperty(IPropertyStore* store, const PROPERTYKEY& key) {
    PROPVARIANT value;
    PropVariantInit(&value);
    std::wstring out;
    if (SUCCEEDED(store->GetValue(key, &value)) && value.vt == VT_LPWSTR && value.pwszVal) {
        out = value.pwszVal;
    }
    PropVariantClear(&value);
    return out;
}

DeviceType classify(IPropertyStore* store) {
    const std::wstring bus = stringProperty(store, kEnumeratorName);
    if (bus.rfind(L"BTH", 0) == 0) return DeviceType::Bluetooth;
    if (bus == L"USB") return DeviceType::Usb;
    PROPVARIANT value;
    PropVariantInit(&value);
    UINT formFactor = UnknownFormFactor;
    if (SUCCEEDED(store->GetValue(PKEY_AudioEndpoint_FormFactor, &value)) && value.vt == VT_UI4) {
        formFactor = value.uintVal;
    }
    PropVariantClear(&value);
    if (formFactor == DigitalAudioDisplayDevice) return DeviceType::Hdmi;
    if (formFactor == SPDIF) return DeviceType::Spdif;
    if (bus == L"HDAUDIO") return DeviceType::Analog;
    return DeviceType::Other;  // virtual cables and anything else
}

std::wstring processImagePath(DWORD pid) {
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) return {};
    wchar_t path[MAX_PATH * 2];
    DWORD size = static_cast<DWORD>(std::size(path));
    std::wstring out;
    if (QueryFullProcessImageNameW(process, 0, path, &size)) out.assign(path, size);
    CloseHandle(process);
    return out;
}

// What the executable calls itself ("Google Chrome"), else its file name without
// ".exe". Stable across runs, which matters: it is what saved routing is keyed by.
std::string applicationName(const std::wstring& imagePath) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(imagePath.c_str(), &ignored);
    if (size > 0) {
        std::vector<BYTE> data(size);
        if (GetFileVersionInfoW(imagePath.c_str(), 0, size, data.data())) {
            struct Translation {
                WORD language;
                WORD codePage;
            };
            Translation* translations = nullptr;
            UINT length = 0;
            if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation",
                               reinterpret_cast<void**>(&translations), &length) &&
                length >= sizeof(Translation)) {
                wchar_t key[64];
                swprintf(key, std::size(key), L"\\StringFileInfo\\%04x%04x\\FileDescription",
                         translations[0].language, translations[0].codePage);
                wchar_t* description = nullptr;
                UINT chars = 0;
                if (VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&description),
                                   &chars) &&
                    chars > 1 && description != nullptr) {
                    std::wstring text(description);
                    while (!text.empty() && iswspace(text.back())) text.pop_back();
                    if (!text.empty()) return toUtf8(text);
                }
            }
        }
    }
    std::wstring stem = imagePath.substr(imagePath.find_last_of(L"\\/") + 1);
    if (stem.size() > 4 && _wcsicmp(stem.c_str() + stem.size() - 4, L".exe") == 0) {
        stem.resize(stem.size() - 4);
    }
    return toUtf8(stem);
}

std::wstring lowered(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return towlower(c); });
    return s;
}

std::unordered_map<DWORD, DWORD> parentProcesses() {
    std::unordered_map<DWORD, DWORD> parents;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return parents;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
        parents[entry.th32ProcessID] = entry.th32ParentProcessID;
    }
    CloseHandle(snapshot);
    return parents;
}

// Sonero's own files under %LOCALAPPDATA%\Sonero. Two ledgers live there, because
// Windows remembers both an application's output and its volume by executable, for
// good: whatever Sonero changed must be undone even after a crash, by the next run.
std::wstring stateFilePath(const wchar_t* name) {
    PWSTR base = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) {
        path = std::wstring(base) + L"\\Sonero";
        CreateDirectoryW(path.c_str(), nullptr);
        path += L"\\";
        path += name;
    }
    CoTaskMemFree(base);
    return path;
}

struct ChannelControl {
    float volume = 1.0f;
    float gain = 1.0f;  // linear trim, up to 2 (+6 dB) — sessions stop at unity
    float balance = 0.0f;
    bool muted = false;
    float streamLevel = 1.0f;
};

struct AppGroup {
    std::uint32_t id = 0;
    std::string name;
    ChannelId channel = ChannelId::System;
    bool live = false;
};

// A Windows audio session: one application's stream on one endpoint.
struct Session {
    ComPtr<IAudioSessionControl2> control;
    ComPtr<ISimpleAudioVolume> volume;
    ComPtr<IChannelAudioVolume> channels;
    ComPtr<IAudioMeterInformation> meter;
    DWORD pid = 0;
    std::wstring appKey;    // lower-cased image path
    std::wstring deviceId;  // endpoint it plays on
    bool active = false;
    bool seen = false;

    // What it was before Sonero touched it, put back on shutdown.
    bool touched = false;
    float originalVolume = 1.0f;
    BOOL originalMute = FALSE;
    std::vector<float> originalChannels;

    float appliedVolume = -1.0f;
    int appliedMute = -1;
    float appliedBalance = 0.0f;
    bool processed = false;  // captured into a channel engine: the engine does the rest
    // Processing on, but still playing elsewhere since this tick (0 = it is not).
    ULONGLONG strandedSince = 0;

    // Linear gains applied, for scaling the (pre-volume) meter to what is heard.
    float meterLeft = 1.0f;
    float meterRight = 1.0f;
};

}  // namespace

// --- State ------------------------------------------------------------------------

struct WasapiManager::Impl {
    // --- Shared with the UI (guarded by mutex) ---
    mutable std::mutex mutex;
    std::array<ChannelControl, kChannelCount> controls{};
    std::array<std::string, kChannelCount> channelOutput{};  // endpoint id, "" = default
    std::map<std::wstring, AppGroup> apps;                   // by appKey
    std::uint32_t nextAppId = 1;
    std::vector<AudioDevice> outputs;
    std::vector<MicInputDevice> inputs;
    std::unordered_map<std::string, std::uint32_t> deviceIndex;
    std::uint32_t nextDeviceIndex = 1;
    std::unordered_map<std::uint32_t, float> deviceVolumes;
    std::vector<std::pair<std::uint32_t, float>> pendingDeviceVolumes;
    std::string defaultOutput;
    std::string defaultInput;
    std::string processingDevice;
    std::string processingProblem;
    bool processingActive = false;
    std::string processingInUse;               // the resolved device while active
    std::vector<std::string> processingPending;  // display names, see IDirectRouting
    std::string micChosen;
    std::string micActive;
    std::string micOutput;
    bool micLive = false;
    bool micMonitor = false;
    bool resetOutputsRequested = false;

    std::atomic<std::uint64_t> appsRevision{0};
    std::atomic<std::uint64_t> devicesRevision{0};
    std::atomic<std::uint64_t> inputsRevision{0};
    std::array<std::atomic<float>, kChannelCount> sessionPeakLeft{};
    std::array<std::atomic<float>, kChannelCount> sessionPeakRight{};

    // Engines: settings may be handed to them from any thread; update() only from
    // the control thread.
    std::array<std::unique_ptr<win::WinChannel>, kChannelCount> engines;
    win::WinMic mic;

    BackendState state = BackendState::Uninitialized;
    AudioServerInfo info;

    // --- Control thread ---
    std::thread thread;
    HANDLE wakeEvent = nullptr;
    HANDLE stopEvent = nullptr;
    HANDLE readyEvent = nullptr;
    bool comReady = false;  // written before readyEvent, read after it

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<PolicyFactory> policy;
    std::uint32_t build = 0;
    std::unordered_map<std::wstring, Session> sessions;  // by session instance id
    std::unordered_map<std::string, ComPtr<IAudioEndpointVolume>> endpointVolumes;
    std::unordered_map<DWORD, std::wstring> movedProcesses;  // pid -> endpoint we set
    std::string automaticPick;  // last automatic processing device, kept while it qualifies
    std::set<std::wstring> ledger;  // image paths moved and not yet put back
    // Image paths seen recording from an input this run: call applications. Never
    // processed. A screen share leaves out the sharing app's own process, but not
    // Sonero playing that app's audio, so a processed call was sent back to the call.
    std::set<std::wstring> callApps;
    std::wstring ledgerPath;
    // Each application's volume and mute from before Sonero first touched it, by
    // image path. Kept on disk until put back, so a run that ended without restoring
    // them hands the real originals to the next one instead of its own settings.
    struct Original {
        float volume = 1.0f;
        bool muted = false;
    };
    std::map<std::wstring, Original> originals;
    std::wstring originalsPath;

    Impl() {
        for (auto& engine : engines) engine = std::make_unique<win::WinChannel>();
        for (std::size_t i = 0; i < kChannelCount; ++i) {
            sessionPeakLeft[i].store(0.0f);
            sessionPeakRight[i].store(0.0f);
        }
    }

    void wake() const {
        if (wakeEvent != nullptr) SetEvent(wakeEvent);
    }

    // Control thread
    void run();
    void refreshDevices();
    void refreshSessions();
    void applyRouting();
    void readMeters();
    void restoreEverything();
    void moveProcess(DWORD pid, const std::wstring& imagePath, const std::wstring& endpoint);
    void loadLedger();
    void saveLedger() const;
    void loadOriginals();
    void saveOriginals() const;
};

// --- Lifecycle --------------------------------------------------------------------

WasapiManager::WasapiManager() : impl_(std::make_unique<Impl>()) {}

WasapiManager::~WasapiManager() { shutdown(); }

bool WasapiManager::initialize() {
    Impl& d = *impl_;
    if (d.thread.joinable()) return d.state == BackendState::Available;
    d.wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    d.stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d.readyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d.thread = std::thread([&d] { d.run(); });
    WaitForSingleObject(d.readyEvent, 5000);
    // `comReady` and `build` were written before readyEvent was set.
    d.state = d.comReady ? BackendState::Available : BackendState::Unavailable;
    d.info.name = "Windows Audio (WASAPI)";
    d.info.version = "10.0." + std::to_string(d.build);
    return d.state == BackendState::Available;
}

void WasapiManager::shutdown() {
    Impl& d = *impl_;
    if (d.thread.joinable()) {
        SetEvent(d.stopEvent);
        d.thread.join();
    }
    for (HANDLE* h : {&d.wakeEvent, &d.stopEvent, &d.readyEvent}) {
        if (*h != nullptr) {
            CloseHandle(*h);
            *h = nullptr;
        }
    }
    d.state = BackendState::Uninitialized;
}

BackendState WasapiManager::state() const noexcept { return impl_->state; }
bool WasapiManager::isAvailable() const noexcept {
    return impl_->state == BackendState::Available;
}
AudioServerInfo WasapiManager::serverInfo() const { return impl_->info; }

void WasapiManager::Impl::run() {
    const HRESULT comInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    build = windowsBuild();
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(&enumerator));
    if (FAILED(hr)) {
        log::error("Windows audio: no device enumerator ({})", win::hresultText(hr));
        SetEvent(readyEvent);
        if (SUCCEEDED(comInit)) CoUninitialize();
        return;
    }

    HSTRING className = nullptr;
    static constexpr wchar_t kPolicyClass[] = L"Windows.Media.Internal.AudioPolicyConfig";
    if (SUCCEEDED(WindowsCreateString(kPolicyClass, static_cast<UINT32>(std::size(kPolicyClass) - 1),
                                      &className))) {
        if (FAILED(RoGetActivationFactory(className, __uuidof(IAudioPolicyConfigFactory),
                                          reinterpret_cast<void**>(policy.GetAddressOf())))) {
            RoGetActivationFactory(className, __uuidof(IAudioPolicyConfigFactoryDownlevel),
                                   reinterpret_cast<void**>(policy.GetAddressOf()));
        }
        WindowsDeleteString(className);
    }
    if (!policy) log::warn("Windows audio: per-application outputs are unavailable");

    ledgerPath = stateFilePath(L"moved-applications.txt");
    originalsPath = stateFilePath(L"application-volumes.txt");
    loadLedger();
    loadOriginals();
    refreshDevices();
    refreshSessions();
    applyRouting();
    comReady = true;
    SetEvent(readyEvent);
    log::info("Windows audio: {} outputs, {} inputs, {} sessions", outputs.size(), inputs.size(),
              sessions.size());

    // Meters at ~40 Hz, sessions twice a second, devices every second and a half —
    // and everything at once whenever the UI changes something.
    const HANDLE waits[2] = {stopEvent, wakeEvent};
    ULONGLONG lastSessions = GetTickCount64();
    ULONGLONG lastDevices = lastSessions;
    for (;;) {
        const DWORD woke = WaitForMultipleObjects(2, waits, FALSE, 25);
        if (woke == WAIT_OBJECT_0) break;
        const ULONGLONG now = GetTickCount64();
        const bool asked = woke == WAIT_OBJECT_0 + 1;
        if (asked || now - lastDevices >= 1500) {
            refreshDevices();
            lastDevices = now;
        }
        if (asked || now - lastSessions >= 500) {
            refreshSessions();
            applyRouting();
            lastSessions = now;
        }
        readMeters();
    }

    restoreEverything();
    for (auto& engine : engines) engine->stop();
    mic.stop();
    sessions.clear();
    endpointVolumes.clear();
    policy.Reset();
    enumerator.Reset();
    if (SUCCEEDED(comInit)) CoUninitialize();
}

// --- Devices ------------------------------------------------------------------------

void WasapiManager::Impl::refreshDevices() {
    std::vector<AudioDevice> newOutputs;
    std::vector<MicInputDevice> newInputs;
    std::unordered_map<std::string, ComPtr<IAudioEndpointVolume>> volumes;
    std::vector<std::pair<std::string, float>> levels;

    for (const EDataFlow flow : {eRender, eCapture}) {
        ComPtr<IMMDeviceCollection> collection;
        if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection))) continue;
        UINT count = 0;
        collection->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> device;
            ComPtr<IPropertyStore> store;
            LPWSTR id = nullptr;
            if (FAILED(collection->Item(i, &device)) || FAILED(device->GetId(&id))) continue;
            const std::string name = toUtf8(id);
            CoTaskMemFree(id);
            if (FAILED(device->OpenPropertyStore(STGM_READ, &store))) continue;
            const std::string description = toUtf8(stringProperty(store.Get(), PKEY_Device_FriendlyName));
            const DeviceType type = classify(store.Get());
            if (flow == eCapture) {
                newInputs.push_back({name, description, type});
                continue;
            }
            AudioDevice dev;
            dev.name = name;
            dev.description = description;
            dev.type = type;
            newOutputs.push_back(std::move(dev));

            ComPtr<IAudioEndpointVolume> volume;
            if (const auto it = endpointVolumes.find(name); it != endpointVolumes.end()) {
                volume = it->second;
            } else {
                device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                 reinterpret_cast<void**>(volume.GetAddressOf()));
            }
            if (volume) {
                float level = 1.0f;
                if (SUCCEEDED(volume->GetMasterVolumeLevelScalar(&level))) levels.emplace_back(name, level);
                volumes[name] = volume;
            }
        }
    }

    const auto defaultOf = [&](EDataFlow flow) {
        ComPtr<IMMDevice> device;
        LPWSTR id = nullptr;
        std::string out;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device)) &&
            SUCCEEDED(device->GetId(&id))) {
            out = toUtf8(id);
            CoTaskMemFree(id);
        }
        return out;
    };
    const std::string newDefaultOutput = defaultOf(eRender);
    const std::string newDefaultInput = defaultOf(eCapture);

    std::sort(newOutputs.begin(), newOutputs.end(), [](const AudioDevice& a, const AudioDevice& b) {
        if (a.type != b.type) return a.type < b.type;
        return a.description < b.description;
    });
    std::sort(newInputs.begin(), newInputs.end(),
              [](const MicInputDevice& a, const MicInputDevice& b) {
                  return a.description < b.description;
              });

    // Volumes the UI asked for, applied on this thread like every other COM call.
    std::vector<std::pair<std::uint32_t, float>> pending;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        pending.swap(pendingDeviceVolumes);
    }

    const std::lock_guard<std::mutex> lock(mutex);
    for (AudioDevice& dev : newOutputs) {
        auto [it, added] = deviceIndex.try_emplace(dev.name, nextDeviceIndex);
        if (added) ++nextDeviceIndex;
        dev.nodeId = it->second;
        dev.serial = it->second;
    }
    for (const auto& [nodeId, level] : pending) {
        for (const AudioDevice& dev : newOutputs) {
            if (dev.nodeId != nodeId) continue;
            if (const auto v = volumes.find(dev.name); v != volumes.end()) {
                v->second->SetMasterVolumeLevelScalar(std::clamp(level, 0.0f, 1.0f), nullptr);
                deviceVolumes[nodeId] = level;
            }
        }
    }
    for (const auto& [name, level] : levels) {
        bool pendingHere = false;
        const std::uint32_t nodeId = deviceIndex[name];
        for (const auto& p : pending) pendingHere |= p.first == nodeId;
        if (!pendingHere) deviceVolumes[nodeId] = level;
    }
    endpointVolumes.swap(volumes);

    const auto sameOutputs = [&] {
        if (newOutputs.size() != outputs.size()) return false;
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            if (outputs[i].name != newOutputs[i].name ||
                outputs[i].description != newOutputs[i].description) {
                return false;
            }
        }
        return true;
    };
    const auto sameInputs = [&] {
        if (newInputs.size() != inputs.size()) return false;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            if (inputs[i].name != newInputs[i].name) return false;
        }
        return true;
    };
    if (!sameOutputs() || newDefaultOutput != defaultOutput) {
        outputs = std::move(newOutputs);
        defaultOutput = newDefaultOutput;
        devicesRevision.fetch_add(1);
    }
    if (!sameInputs() || newDefaultInput != defaultInput) {
        inputs = std::move(newInputs);
        defaultInput = newDefaultInput;
        inputsRevision.fetch_add(1);
    }
}

// --- Sessions -----------------------------------------------------------------------

void WasapiManager::Impl::refreshSessions() {
    for (auto& [key, s] : sessions) s.seen = false;
    const DWORD self = GetCurrentProcessId();
    std::unordered_map<DWORD, std::wstring> imageCache;
    std::map<std::wstring, std::string> newApps;  // appKey -> display name

    ComPtr<IMMDeviceCollection> collection;
    if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection))) {
        UINT count = 0;
        collection->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> device;
            LPWSTR rawId = nullptr;
            if (FAILED(collection->Item(i, &device)) || FAILED(device->GetId(&rawId))) continue;
            const std::wstring deviceId = rawId;
            CoTaskMemFree(rawId);

            ComPtr<IAudioSessionManager2> manager;
            ComPtr<IAudioSessionEnumerator> list;
            if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(manager.GetAddressOf()))) ||
                FAILED(manager->GetSessionEnumerator(&list))) {
                continue;
            }
            int sessionCount = 0;
            list->GetCount(&sessionCount);
            for (int j = 0; j < sessionCount; ++j) {
                ComPtr<IAudioSessionControl> control;
                ComPtr<IAudioSessionControl2> control2;
                if (FAILED(list->GetSession(j, &control)) || FAILED(control.As(&control2))) continue;
                AudioSessionState state = AudioSessionStateExpired;
                control2->GetState(&state);
                if (state == AudioSessionStateExpired) continue;
                if (control2->IsSystemSoundsSession() == S_OK) continue;
                DWORD pid = 0;
                if (FAILED(control2->GetProcessId(&pid)) || pid == 0 || pid == self) continue;

                LPWSTR rawInstance = nullptr;
                if (FAILED(control2->GetSessionInstanceIdentifier(&rawInstance))) continue;
                const std::wstring instance = rawInstance;
                CoTaskMemFree(rawInstance);

                auto image = imageCache.find(pid);
                if (image == imageCache.end()) {
                    image = imageCache.emplace(pid, processImagePath(pid)).first;
                }
                if (image->second.empty()) continue;  // a protected process: leave it alone
                const std::wstring appKey = lowered(image->second);

                Session& s = sessions[instance];
                if (!s.control) {
                    s.control = control2;
                    control.As(&s.volume);
                    control.As(&s.channels);
                    control.As(&s.meter);
                    s.pid = pid;
                    s.appKey = appKey;
                }
                s.deviceId = deviceId;
                s.active = state == AudioSessionStateActive;
                s.seen = true;

                // Processes Sonero moved before a crash: put them back unless they
                // are about to be moved again anyway (applyRouting decides).
                if (ledger.count(appKey) != 0 && movedProcesses.count(pid) == 0) {
                    movedProcesses[pid] = L"\x1";  // unknown: forces a decision below
                }

                if (newApps.count(appKey) == 0) {
                    newApps[appKey] = applicationName(image->second);
                }
            }
        }
    }

    for (auto it = sessions.begin(); it != sessions.end();) {
        it = it->second.seen ? std::next(it) : sessions.erase(it);
    }

    // Who records from an input: a call. Kept for the rest of the run, so an app does
    // not move back and forth as it opens and closes its microphone.
    ComPtr<IMMDeviceCollection> inputs;
    if (SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &inputs))) {
        UINT count = 0;
        inputs->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> device;
            ComPtr<IAudioSessionManager2> manager;
            ComPtr<IAudioSessionEnumerator> list;
            if (FAILED(inputs->Item(i, &device)) ||
                FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(manager.GetAddressOf()))) ||
                FAILED(manager->GetSessionEnumerator(&list))) {
                continue;
            }
            int sessionCount = 0;
            list->GetCount(&sessionCount);
            for (int j = 0; j < sessionCount; ++j) {
                ComPtr<IAudioSessionControl> control;
                ComPtr<IAudioSessionControl2> control2;
                if (FAILED(list->GetSession(j, &control)) || FAILED(control.As(&control2))) continue;
                AudioSessionState state = AudioSessionStateExpired;
                control2->GetState(&state);
                DWORD pid = 0;
                if (state != AudioSessionStateActive || FAILED(control2->GetProcessId(&pid)) ||
                    pid == 0 || pid == self) {
                    continue;
                }
                auto image = imageCache.find(pid);
                if (image == imageCache.end()) {
                    image = imageCache.emplace(pid, processImagePath(pid)).first;
                }
                if (image->second.empty()) continue;
                if (callApps.insert(lowered(image->second)).second) {
                    log::info("Windows audio: {} records from an input — a call, so it plays "
                              "directly, without processing",
                              applicationName(image->second));
                }
            }
        }
    }

    bool changed = false;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        for (auto& [key, app] : apps) {
            const bool live = newApps.count(key) != 0;
            changed |= app.live != live;
            app.live = live;
        }
        for (const auto& [key, name] : newApps) {
            auto [it, added] = apps.try_emplace(key);
            if (added) {
                it->second.id = nextAppId++;
                it->second.name = name;
                it->second.live = true;
                changed = true;
            }
        }
    }
    if (changed) appsRevision.fetch_add(1);
}

// --- Routing --------------------------------------------------------------------

void WasapiManager::Impl::moveProcess(DWORD pid, const std::wstring& imagePath,
                                      const std::wstring& endpoint) {
    const auto current = movedProcesses.find(pid);
    const std::wstring was = current != movedProcesses.end() ? current->second : std::wstring();
    if (was == endpoint || !policy) return;

    HSTRING target = nullptr;
    if (!endpoint.empty()) {
        const std::wstring id = policyDeviceId(endpoint);
        if (FAILED(WindowsCreateString(id.c_str(), static_cast<UINT32>(id.size()), &target))) return;
    }
    // Console and multimedia: the two roles Settings sets, and the ones a default
    // stream follows. Communications too: voice apps (Discord, Teams) play the call on
    // the default communications device, and application loopback takes every stream
    // of a process, so a call left there was heard twice — once straight, once through
    // the channel.
    const HRESULT a = policy->SetPersistedDefaultAudioEndpoint(pid, eRender, eConsole, target);
    const HRESULT b = policy->SetPersistedDefaultAudioEndpoint(pid, eRender, eMultimedia, target);
    const HRESULT c =
        policy->SetPersistedDefaultAudioEndpoint(pid, eRender, eCommunications, target);
    if (target != nullptr) WindowsDeleteString(target);
    if (FAILED(c)) {
        log::warn("Windows audio: could not move the calls of process {} ({})", pid,
                  win::hresultText(c));
    }

    if (FAILED(a) || FAILED(b)) {
        log::warn("Windows audio: could not move process {} ({})", pid,
                  win::hresultText(FAILED(a) ? a : b));
        // Recorded anyway, so a refusal is not retried twice a second.
        movedProcesses[pid] = endpoint;
        return;
    }
    if (endpoint.empty()) {
        movedProcesses.erase(pid);
        if (ledger.erase(imagePath) != 0) saveLedger();
    } else {
        movedProcesses[pid] = endpoint;
        if (ledger.insert(imagePath).second) saveLedger();
    }
}

void WasapiManager::Impl::applyRouting() {
    // A copy of what the UI asked for, so no lock is held across COM calls.
    std::array<ChannelControl, kChannelCount> control;
    std::array<std::string, kChannelCount> outputsWanted;
    std::map<std::wstring, ChannelId> appChannel;
    std::string processing;
    std::string defaultOut;
    std::set<std::string> present;
    std::vector<AudioDevice> outputsNow;
    std::string micChosenNow;
    std::string micOutputNow;
    std::vector<MicInputDevice> inputsNow;
    std::string defaultIn;
    bool micRun = false;
    bool resetOutputs = false;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        resetOutputs = std::exchange(resetOutputsRequested, false);
        control = controls;
        outputsWanted = channelOutput;
        for (const auto& [key, app] : apps) appChannel[key] = app.channel;
        processing = processingDevice;
        defaultOut = defaultOutput;
        for (const AudioDevice& dev : outputs) present.insert(dev.name);
        outputsNow = outputs;
        micChosenNow = micChosen;
        micOutputNow = micOutput;
        inputsNow = inputs;
        defaultIn = defaultInput;
        micRun = micLive || micMonitor || !micOutput.empty();
    }

    // Is processing usable right now, and if not, why not.
    std::string problem;
    if (processing == IDirectRouting::kAutomatic) {
        // Not where anything is meant to be heard: the channels' outputs, the
        // microphone's, or an output some application plays to by its own choice.
        std::vector<std::string> excluded;
        for (const std::string& out : outputsWanted) {
            if (!out.empty()) excluded.push_back(out);
        }
        if (!micOutputNow.empty()) excluded.push_back(micOutputNow);
        std::vector<std::string> busy;
        for (const auto& [key, s] : sessions) {
            if (!s.active) continue;
            // Ours: moved there this run, or by an earlier one (Windows kept the move,
            // so the application starts on the old pick before it is moved again).
            const auto moved = movedProcesses.find(s.pid);
            const bool ours = (moved != movedProcesses.end() && moved->second == s.deviceId) ||
                              ledger.count(s.appKey) != 0;
            if (!ours) busy.push_back(toUtf8(s.deviceId));
        }
        processing = WasapiManager::pickProcessingDevice(outputsNow, defaultOut, excluded, busy,
                                                         automaticPick);
        if (processing != automaticPick) {
            log::info("Windows audio: processing automatically through {}",
                      processing.empty() ? std::string("(nothing free)") : processing);
            automaticPick = processing;
        }
        if (processing.empty()) {
            problem = "No free output to process through: every output is the default, a "
                      "channel's output, or in use. An unused HDMI or S/PDIF output is "
                      "enough — a monitor's, for example.";
        }
    }
    if (!processing.empty()) {
        if (present.count(processing) == 0) {
            problem = "The processing device is not connected.";
        } else if (build < kLoopbackBuild) {
            problem = "Processing needs Windows 11: earlier versions cannot capture one "
                      "application at a time.";
        } else if (!policy) {
            problem = "This version of Windows does not let Sonero move applications "
                      "to another output.";
        } else if (processing == defaultOut) {
            problem = "The processing device is also the default output, so everything "
                      "would play twice. Choose another default output in Windows' sound "
                      "settings, or another processing device.";
        }
    }
    const bool processingOn = !processing.empty() && problem.empty();
    const std::wstring processingId = toWide(processing);

    // Where a channel plays: its own choice while connected, else the default — and
    // never into the processing device itself.
    const auto outputFor = [&](ChannelId ch) -> std::string {
        const std::string& wanted = outputsWanted[channelIndex(ch)];
        if (wanted.empty() || present.count(wanted) == 0) return {};
        if (processingOn && wanted == processing) return {};
        return wanted;
    };
    const auto channelOf = [&](const std::wstring& appKey) {
        const auto it = appChannel.find(appKey);
        const ChannelId ch = it != appChannel.end() ? it->second : ChannelId::System;
        return ch == ChannelId::Microphone ? ChannelId::System : ch;
    };

    // 0. Asked to put everything back: Windows' own reset, then nothing is known to be
    // moved any more, and step 1 moves again whatever should be.
    if (resetOutputs && policy) {
        const HRESULT hr = policy->ClearAllPersistedApplicationDefaultEndpoints();
        log::info("Windows audio: every application back on the default output ({})",
                  win::hresultText(hr));
        if (SUCCEEDED(hr)) {
            movedProcesses.clear();
            ledger.clear();
            saveLedger();
        }
    }

    // 1. Where each process should play.
    std::unordered_map<DWORD, std::pair<std::wstring, std::wstring>> wantedEndpoint;  // pid -> (image, endpoint)
    for (const auto& [key, s] : sessions) {
        const ChannelId ch = channelOf(s.appKey);
        std::wstring endpoint;
        if (processingOn && callApps.count(s.appKey) == 0) {
            endpoint = processingId;
        } else if (const std::string out = outputFor(ch); !out.empty()) {
            endpoint = toWide(out);
        }
        wantedEndpoint[s.pid] = {s.appKey, endpoint};
    }
    for (const auto& [pid, target] : wantedEndpoint) {
        moveProcess(pid, target.first, target.second);
    }
    // Processes that went away: forget them. Their image stays in the ledger until a
    // later process of it is put back.
    for (auto it = movedProcesses.begin(); it != movedProcesses.end();) {
        it = wantedEndpoint.count(it->first) != 0 ? std::next(it) : movedProcesses.erase(it);
    }

    // 2. Which processes each channel captures: those actually playing on the
    // processing device. A process whose parent is captured already comes along with
    // it (the capture includes the tree), so only the topmost one is opened.
    std::array<std::vector<std::uint32_t>, kChannelCount> captures;
    std::unordered_set<DWORD> processedPids;
    if (processingOn) {
        std::unordered_set<DWORD> candidates;
        for (const auto& [key, s] : sessions) {
            if (s.active && s.deviceId == processingId && callApps.count(s.appKey) == 0) {
                candidates.insert(s.pid);
            }
        }
        const auto parents = parentProcesses();
        const auto hasCapturedAncestor = [&](DWORD pid) {
            for (int depth = 0; depth < 32; ++depth) {
                const auto it = parents.find(pid);
                if (it == parents.end() || it->second == 0 || it->second == pid) return false;
                pid = it->second;
                if (candidates.count(pid) != 0) return true;
            }
            return false;
        };
        for (const auto& [key, s] : sessions) {
            if (!s.active || s.deviceId != processingId || callApps.count(s.appKey) != 0) continue;
            processedPids.insert(s.pid);
            if (hasCapturedAncestor(s.pid)) continue;
            auto& list = captures[channelIndex(channelOf(s.appKey))];
            if (std::find(list.begin(), list.end(), s.pid) == list.end()) list.push_back(s.pid);
        }
    }
    for (const ChannelId ch : kAllChannels) {
        if (ch == ChannelId::Microphone) continue;
        const std::string out = outputFor(ch);
        engines[channelIndex(ch)]->update(captures[channelIndex(ch)], toWide(out));
    }

    // Applications still playing elsewhere a while after the move. One that follows
    // its new output does so within a second; past three it is waiting for a restart,
    // or chose its own output.
    std::set<std::wstring> stranded;  // appKeys
    const ULONGLONG now = GetTickCount64();
    for (auto& [key, s] : sessions) {
        const bool elsewhere = processingOn && s.active && s.deviceId != processingId &&
                               callApps.count(s.appKey) == 0;
        if (!elsewhere) {
            s.strandedSince = 0;
            continue;
        }
        if (s.strandedSince == 0) s.strandedSince = now;
        if (now - s.strandedSince >= 3000) stranded.insert(s.appKey);
    }

    // 3. Session volumes. A processed session stays at unity — the capture taps it
    // after its own volume, and the channel's chain applies the fader.
    for (auto& [key, s] : sessions) {
        if (!s.volume) continue;
        const ChannelId ch = channelOf(s.appKey);
        const ChannelControl& c = control[channelIndex(ch)];
        s.processed = processedPids.count(s.pid) != 0 && s.deviceId == processingId;
        const float volume = s.processed ? 1.0f : std::clamp(c.volume * c.gain, 0.0f, 1.0f);
        const bool muted = !s.processed && c.muted;
        const float balance = s.processed ? 0.0f : c.balance;
        // Balance only ever attenuates one side, as in the chain.
        const float left = balance > 0.0f ? 1.0f - balance : 1.0f;
        const float right = balance < 0.0f ? 1.0f + balance : 1.0f;

        // A channel at 100%, unmuted and centred asks nothing of the session, so an
        // application Sonero never needed to change is left exactly as the user set it
        // — and a second backend in the same session (a test run beside the app) has
        // nothing to restore and nothing to fight over. Unless a previous run left a
        // value to put back: then it is taken over, so shutdown restores it.
        const bool neutral = volume > 1.0f - 1e-4f && !muted && balance == 0.0f;
        if (!s.touched && neutral && originals.count(s.appKey) == 0) {
            s.meterLeft = 1.0f;
            s.meterRight = 1.0f;
            continue;
        }

        if (!s.touched) {
            if (const auto known = originals.find(s.appKey); known != originals.end()) {
                // Recorded before Sonero last changed it — the session's own value now
                // may be what an unfinished run left behind.
                s.originalVolume = known->second.volume;
                s.originalMute = known->second.muted ? TRUE : FALSE;
            } else {
                s.volume->GetMasterVolume(&s.originalVolume);
                s.volume->GetMute(&s.originalMute);
                originals[s.appKey] = {s.originalVolume, s.originalMute != FALSE};
                saveOriginals();
            }
            UINT32 n = 0;
            if (s.channels && SUCCEEDED(s.channels->GetChannelCount(&n))) {
                s.originalChannels.assign(n, 1.0f);
                if (n > 0) s.channels->GetAllVolumes(n, s.originalChannels.data());
            }
            s.touched = true;
        }
        if (std::abs(volume - s.appliedVolume) > 1e-4f) {
            s.volume->SetMasterVolume(volume, nullptr);
            s.appliedVolume = volume;
        }
        if (static_cast<int>(muted) != s.appliedMute) {
            s.volume->SetMute(muted ? TRUE : FALSE, nullptr);
            s.appliedMute = muted ? 1 : 0;
        }
        if (std::abs(balance - s.appliedBalance) > 1e-4f && s.channels &&
            s.originalChannels.size() >= 2) {
            s.channels->SetChannelVolume(0, left, nullptr);
            s.channels->SetChannelVolume(1, right, nullptr);
            s.appliedBalance = balance;
        }
        s.meterLeft = muted ? 0.0f : volume * left;
        s.meterRight = muted ? 0.0f : volume * right;
    }

    // 4. The microphone.
    const std::string micTarget = resolveMicTarget(micChosenNow, defaultIn, inputsNow);
    const std::string micOut = present.count(micOutputNow) != 0 ? micOutputNow : std::string();
    bool monitorOn = false;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        monitorOn = micMonitor;
    }
    mic.update(micRun ? toWide(micTarget) : std::wstring(), toWide(micOut), monitorOn);

    const std::lock_guard<std::mutex> lock(mutex);
    processingProblem = problem;
    processingActive = processingOn;
    processingInUse = processingOn ? processing : std::string();
    processingPending.clear();
    for (const std::wstring& key : stranded) {
        if (const auto it = apps.find(key); it != apps.end()) {
            processingPending.push_back(it->second.name);
        }
    }
    if (micActive != (mic.capturing() ? micTarget : std::string())) {
        micActive = mic.capturing() ? micTarget : std::string();
        inputsRevision.fetch_add(1);
    }
}

void WasapiManager::Impl::readMeters() {
    std::array<float, kChannelCount> left{};
    std::array<float, kChannelCount> right{};
    std::map<std::wstring, ChannelId> appChannel;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        for (const auto& [key, app] : apps) appChannel[key] = app.channel;
    }
    for (const auto& [key, s] : sessions) {
        if (!s.meter || s.processed || !s.active) continue;
        // The session meter reads before the session volume; scaled here to what is
        // heard, so it matches a processed channel's post-fader meter.
        float peaks[2] = {0.0f, 0.0f};
        UINT count = 0;
        if (SUCCEEDED(s.meter->GetMeteringChannelCount(&count)) && count >= 2) {
            s.meter->GetChannelsPeakValues(2, peaks);
        } else {
            s.meter->GetPeakValue(&peaks[0]);
            peaks[1] = peaks[0];
        }
        const auto it = appChannel.find(s.appKey);
        ChannelId ch = it != appChannel.end() ? it->second : ChannelId::System;
        if (ch == ChannelId::Microphone) ch = ChannelId::System;
        const std::size_t i = channelIndex(ch);
        left[i] = std::max(left[i], peaks[0] * s.meterLeft);
        right[i] = std::max(right[i], peaks[1] * s.meterRight);
    }
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        if (left[i] > sessionPeakLeft[i].load(std::memory_order_relaxed)) {
            sessionPeakLeft[i].store(left[i], std::memory_order_relaxed);
        }
        if (right[i] > sessionPeakRight[i].load(std::memory_order_relaxed)) {
            sessionPeakRight[i].store(right[i], std::memory_order_relaxed);
        }
    }
}

void WasapiManager::Impl::restoreEverything() {
    std::set<std::wstring> restored;
    for (auto& [key, s] : sessions) {
        if (!s.touched || !s.volume) continue;
        const bool ok = SUCCEEDED(s.volume->SetMasterVolume(s.originalVolume, nullptr)) &&
                        SUCCEEDED(s.volume->SetMute(s.originalMute, nullptr));
        if (s.channels && !s.originalChannels.empty()) {
            s.channels->SetAllVolumes(static_cast<UINT32>(s.originalChannels.size()),
                                      s.originalChannels.data(), nullptr);
        }
        if (ok) restored.insert(s.appKey);
    }
    // Applications not running now keep their record: Windows still holds Sonero's
    // value for them, and the next run will put the original back.
    for (const std::wstring& app : restored) originals.erase(app);
    saveOriginals();
    std::unordered_map<DWORD, std::wstring> images;
    for (const auto& [key, s] : sessions) images[s.pid] = s.appKey;
    const auto moved = movedProcesses;
    for (const auto& [pid, endpoint] : moved) {
        if (endpoint.empty()) continue;
        const auto it = images.find(pid);
        moveProcess(pid, it != images.end() ? it->second : std::wstring(), {});
    }
}

void WasapiManager::Impl::loadLedger() {
    if (ledgerPath.empty()) return;
    std::ifstream in(ledgerPath);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) ledger.insert(toWide(line));
    }
    if (!ledger.empty()) {
        log::info("Windows audio: {} application(s) still moved from a previous run",
                  ledger.size());
    }
}

void WasapiManager::Impl::saveLedger() const {
    if (ledgerPath.empty()) return;
    std::ofstream out(ledgerPath, std::ios::trunc);
    for (const std::wstring& image : ledger) out << toUtf8(image) << '\n';
}

// One line per application: "<volume> <muted 0|1> <image path>".
void WasapiManager::Impl::loadOriginals() {
    if (originalsPath.empty()) return;
    std::ifstream in(originalsPath);
    float volume = 1.0f;
    int muted = 0;
    std::string image;
    while (in >> volume >> muted && std::getline(in >> std::ws, image)) {
        if (!image.empty()) originals[toWide(image)] = {std::clamp(volume, 0.0f, 1.0f), muted != 0};
    }
    if (!originals.empty()) {
        log::info("Windows audio: {} application volume(s) to put back from a previous run",
                  originals.size());
    }
}

void WasapiManager::Impl::saveOriginals() const {
    if (originalsPath.empty()) return;
    if (originals.empty()) {
        DeleteFileW(originalsPath.c_str());
        return;
    }
    std::ofstream out(originalsPath, std::ios::trunc);
    for (const auto& [image, original] : originals) {
        out << original.volume << ' ' << (original.muted ? 1 : 0) << ' ' << toUtf8(image) << '\n';
    }
}

// --- IAppRouter -------------------------------------------------------------------

std::vector<AppStream> WasapiManager::applications() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    std::vector<AppStream> out;
    for (const auto& [key, app] : impl_->apps) {
        if (!app.live) continue;
        AppStream stream;
        stream.id = app.id;
        stream.name = app.name;
        stream.channel = app.channel;
        out.push_back(std::move(stream));
    }
    std::sort(out.begin(), out.end(),
              [](const AppStream& a, const AppStream& b) { return a.id < b.id; });
    return out;
}

bool WasapiManager::assign(std::uint32_t appId, ChannelId channel) {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        auto it = std::find_if(impl_->apps.begin(), impl_->apps.end(),
                               [&](const auto& entry) { return entry.second.id == appId; });
        if (it == impl_->apps.end()) return false;
        it->second.channel = channel;
        log::info("Router: routed '{}' to channel {}", it->second.name, channelName(channel));
    }
    impl_->appsRevision.fetch_add(1);
    impl_->wake();
    return true;
}

std::uint64_t WasapiManager::revision() const { return impl_->appsRevision.load(); }

// --- IChannelController -----------------------------------------------------------

namespace {
template <typename Change>
void updateEngine(win::WinChannel& engine, Change&& change) {
    dsp::ChannelChainSettings s = engine.settings();
    change(s);
    engine.setSettings(s);
}
}  // namespace

void WasapiManager::setChannelVolume(ChannelId id, float volume) {
    volume = std::clamp(volume, 0.0f, 1.0f);
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->controls[channelIndex(id)].volume = volume;
    }
    updateEngine(*impl_->engines[channelIndex(id)], [&](auto& s) { s.volume = volume; });
    impl_->wake();
}

void WasapiManager::setChannelBalance(ChannelId id, float balance) {
    balance = std::clamp(balance, -1.0f, 1.0f);
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->controls[channelIndex(id)].balance = balance;
    }
    updateEngine(*impl_->engines[channelIndex(id)], [&](auto& s) { s.balance = balance; });
    impl_->wake();
}

void WasapiManager::setChannelGain(ChannelId id, float gain) {
    gain = std::clamp(gain, 0.01f, 2.0f);
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->controls[channelIndex(id)].gain = gain;
    }
    updateEngine(*impl_->engines[channelIndex(id)],
                 [&](auto& s) { s.trimDb = 20.0f * std::log10(gain); });
    impl_->wake();
}

void WasapiManager::setChannelMute(ChannelId id, bool muted) {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->controls[channelIndex(id)].muted = muted;
    }
    updateEngine(*impl_->engines[channelIndex(id)], [&](auto& s) { s.muted = muted; });
    impl_->wake();
}

// There is no stream mix to send to without a virtual device; the level is kept so
// the page shows what was set.
void WasapiManager::setStreamLevel(ChannelId id, float level) {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->controls[channelIndex(id)].streamLevel = std::clamp(level, 0.0f, 1.0f);
}

float WasapiManager::streamLevel(ChannelId id) const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->controls[channelIndex(id)].streamLevel;
}

ChannelLevel WasapiManager::channelLevel(ChannelId id) {
    const std::size_t i = channelIndex(id);
    const win::WinChannelLevels engine = impl_->engines[i]->takeLevels();
    ChannelLevel out;
    out.peakLeft = std::max(engine.peakLeft,
                            impl_->sessionPeakLeft[i].exchange(0.0f, std::memory_order_relaxed));
    out.peakRight = std::max(engine.peakRight,
                             impl_->sessionPeakRight[i].exchange(0.0f, std::memory_order_relaxed));
    return out;
}

void WasapiManager::setChannelOutput(ChannelId id, const std::string& deviceName) {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->channelOutput[channelIndex(id)] = deviceName;
    }
    log::info("Router: channel {} output -> {}", channelName(id),
              deviceName.empty() ? std::string("default") : deviceName);
    impl_->wake();
}

std::string WasapiManager::channelOutput(ChannelId id) const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->channelOutput[channelIndex(id)];
}

// --- IEqualizerController ---------------------------------------------------------

void WasapiManager::applyEqualizer(ChannelId id, const dsp::EqSettings& settings) {
    if (id == ChannelId::Microphone) {
        impl_->mic.setEqualizer(settings);
        return;
    }
    impl_->engines[channelIndex(id)]->setEqualizer(settings);
}

void WasapiManager::applyBassStage(ChannelId id, const dsp::BassStageSettings& settings) {
    if (id == ChannelId::Microphone) return;
    impl_->engines[channelIndex(id)]->setBass(settings);
}

// --- IMicrophoneController --------------------------------------------------------

void WasapiManager::setMicSettings(const dsp::MicSettings& settings) {
    impl_->mic.setSettings(settings);
}
dsp::MicSettings WasapiManager::micSettings() const { return impl_->mic.settings(); }
MicLevels WasapiManager::micLevels() { return impl_->mic.takeLevels(); }
void WasapiManager::setMicNoiseSuppression(bool on) { impl_->mic.setNoiseSuppressionEnabled(on); }
bool WasapiManager::micNoiseSuppression() const { return impl_->mic.noiseSuppressionEnabled(); }
bool WasapiManager::micNoiseSuppressionAvailable() const {
    return dsp::NoiseSuppressor::available();
}
std::string_view WasapiManager::micNoiseSuppressionBackend() const {
    return dsp::NoiseSuppressor::backendName();
}

std::vector<MicInputDevice> WasapiManager::micInputDevices() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->inputs;
}

std::uint64_t WasapiManager::micInputRevision() const { return impl_->inputsRevision.load(); }

std::string WasapiManager::resolveMicTarget(const std::string& chosen,
                                            const std::string& systemDefault,
                                            const std::vector<MicInputDevice>& connected) {
    const auto find = [&](const std::string& name) {
        return std::find_if(connected.begin(), connected.end(),
                            [&](const MicInputDevice& d) { return d.name == name; });
    };
    if (!chosen.empty() && find(chosen) != connected.end()) return chosen;
    const auto fallback = find(systemDefault);
    if (fallback != connected.end() && fallback->type != DeviceType::Bluetooth) return systemDefault;
    return {};
}

bool WasapiManager::setMicCaptureDevice(const std::string& nodeName) {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->micChosen = nodeName;
    }
    impl_->wake();
    return impl_->state == BackendState::Available;
}

std::string WasapiManager::micCaptureDevice() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->micChosen;
}

std::string WasapiManager::micActiveCaptureDevice() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->micActive;
}

std::string WasapiManager::micDefaultInput() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->defaultInput;
}

void WasapiManager::setMicLive(bool live) {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->micLive = live;
    }
    impl_->wake();
}

void WasapiManager::setMicMonitor(bool on, float level) {
    impl_->mic.setMonitorLevel(level);
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->micMonitor = on;
    }
    impl_->wake();
}

void WasapiManager::setMicEchoCancellation(bool, const std::string&) {}

std::string WasapiManager::micDefaultOutput() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->defaultOutput;
}

float WasapiManager::micLatencyMs() const { return impl_->mic.latencyMs(); }

// --- IAudioDevices ----------------------------------------------------------------

std::vector<AudioDevice> WasapiManager::outputDevices() {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->outputs;
}

std::uint64_t WasapiManager::devicesRevision() const { return impl_->devicesRevision.load(); }

float WasapiManager::deviceVolume(std::uint32_t nodeId) {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto it = impl_->deviceVolumes.find(nodeId);
    return it != impl_->deviceVolumes.end() ? it->second : 1.0f;
}

void WasapiManager::setDeviceVolume(std::uint32_t nodeId, float volume) {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->pendingDeviceVolumes.emplace_back(nodeId, volume);
        impl_->deviceVolumes[nodeId] = volume;
    }
    impl_->wake();
}

// --- IDirectRouting ---------------------------------------------------------------

void WasapiManager::setProcessingDevice(const std::string& deviceName) {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->processingDevice = deviceName;
    }
    log::info("Windows audio: processing device -> {}",
              deviceName.empty() ? std::string("off") : deviceName);
    impl_->wake();
}

std::string WasapiManager::processingDevice() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->processingDevice;
}

bool WasapiManager::processingActive() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->processingActive;
}

std::string WasapiManager::processingProblem() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->processingProblem;
}

std::string WasapiManager::processingDeviceInUse() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->processingInUse;
}

std::vector<std::string> WasapiManager::processingPending() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->processingPending;
}

std::string WasapiManager::pickProcessingDevice(const std::vector<AudioDevice>& outputs,
                                                const std::string& defaultOutput,
                                                const std::vector<std::string>& excluded,
                                                const std::vector<std::string>& busy,
                                                const std::string& previous) {
    const auto listed = [](const std::vector<std::string>& list, const std::string& name) {
        return std::find(list.begin(), list.end(), name) != list.end();
    };
    // Lower is better; -1 never qualifies.
    const auto rank = [](DeviceType type) {
        switch (type) {
            case DeviceType::Hdmi:      return 0;
            case DeviceType::Spdif:     return 1;
            case DeviceType::Other:     return 2;  // virtual cables and the like
            case DeviceType::Analog:    return 3;
            case DeviceType::Usb:       return 4;
            case DeviceType::Bluetooth: return -1;  // a headset someone may be wearing
            case DeviceType::System:    return -1;
        }
        return -1;
    };
    const auto qualifies = [&](const AudioDevice& dev) {
        return rank(dev.type) >= 0 && dev.name != defaultOutput && !listed(excluded, dev.name) &&
               !listed(busy, dev.name);
    };

    const AudioDevice* best = nullptr;
    for (const AudioDevice& dev : outputs) {
        if (!qualifies(dev)) continue;
        if (dev.name == previous) return dev.name;
        if (best == nullptr || rank(dev.type) < rank(best->type)) best = &dev;
    }
    return best != nullptr ? best->name : std::string();
}

void WasapiManager::resetApplicationOutputs() {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->resetOutputsRequested = true;
    }
    impl_->wake();
}

void WasapiManager::setMicOutputDevice(const std::string& deviceName) {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->micOutput = deviceName;
    }
    impl_->wake();
}

std::string WasapiManager::micOutputDevice() const {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->micOutput;
}

}  // namespace sonar::audio
