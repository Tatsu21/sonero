#include <QtTest>

#include "audio/win/WasapiManager.h"

using sonar::audio::AudioDevice;
using sonar::audio::BackendState;
using sonar::audio::ChannelId;
using sonar::audio::DeviceType;
using sonar::audio::MicInputDevice;
using sonar::audio::WasapiManager;

// Environment-tolerant, like the PipeWire suite: a CI machine may have no audio
// device at all, and initialize() must still resolve to a definite state. Nothing
// here plays or records anything.
class WasapiManagerTest : public QObject {
    Q_OBJECT

private slots:
    void initialStateIsUninitialized();
    void initializeYieldsDefiniteState();
    void shutdownResetsStateAndRepeats();
    void controlsAreRememberedWithoutHardware();
    void processingIsOffUntilChosen();
    void micFollowsTheDefaultWhenNothingIsChosen();
    void micPrefersTheChosenDeviceWhileConnected();
    void micLeavesABluetoothDefaultAlone();
    void automaticProcessingPrefersASpareHdmi();
    void automaticProcessingAvoidsWhatIsHeard();
    void automaticProcessingKeepsItsPick();
    void automaticProcessingCanFindNothing();
};

void WasapiManagerTest::initialStateIsUninitialized() {
    WasapiManager manager;
    QVERIFY(manager.state() == BackendState::Uninitialized);
    QVERIFY(!manager.isAvailable());
    QCOMPARE(QString::fromUtf8(manager.name().data()), QStringLiteral("Windows Audio"));
}

void WasapiManagerTest::initializeYieldsDefiniteState() {
    WasapiManager manager;
    const bool ok = manager.initialize();
    QVERIFY(manager.state() != BackendState::Uninitialized);
    QCOMPARE(ok, manager.isAvailable());
    manager.shutdown();
}

void WasapiManagerTest::shutdownResetsStateAndRepeats() {
    WasapiManager manager;
    manager.initialize();
    manager.shutdown();
    QVERIFY(manager.state() == BackendState::Uninitialized);
    manager.shutdown();  // twice is fine
    const bool again = manager.initialize();
    QCOMPARE(again, manager.isAvailable());
    manager.shutdown();
}

// What the UI sets must read back the same before, during and after a connection —
// the pages restore their state before the backend has seen any hardware.
void WasapiManagerTest::controlsAreRememberedWithoutHardware() {
    WasapiManager manager;
    manager.setStreamLevel(ChannelId::Game, 0.4f);
    manager.setChannelOutput(ChannelId::Chat, "{0.0.0.00000000}.{not-a-device}");
    QCOMPARE(manager.streamLevel(ChannelId::Game), 0.4f);
    QCOMPARE(QString::fromStdString(manager.channelOutput(ChannelId::Chat)),
             QStringLiteral("{0.0.0.00000000}.{not-a-device}"));
    QCOMPARE(manager.streamLevel(ChannelId::Media), 1.0f);
    // With nothing playing, nothing is measured — and reading twice stays at zero.
    const auto level = manager.channelLevel(ChannelId::Game);
    QCOMPARE(level.peakLeft, 0.0f);
    QCOMPARE(level.peakRight, 0.0f);
}

void WasapiManagerTest::processingIsOffUntilChosen() {
    WasapiManager manager;
    manager.initialize();
    QVERIFY(manager.processingDevice().empty());
    QVERIFY(!manager.processingActive());
    QVERIFY(manager.processingProblem().empty());

    // A device that is not connected is remembered, and explained rather than used.
    manager.setProcessingDevice("{0.0.0.00000000}.{not-a-device}");
    QTRY_VERIFY(!manager.processingProblem().empty());
    QVERIFY(!manager.processingActive());
    manager.setProcessingDevice("");
    QTRY_VERIFY(manager.processingProblem().empty());
    manager.shutdown();
}

void WasapiManagerTest::micFollowsTheDefaultWhenNothingIsChosen() {
    const std::vector<MicInputDevice> connected = {{"builtin", "Built-in", DeviceType::Analog}};
    QCOMPARE(WasapiManager::resolveMicTarget("", "builtin", connected), std::string("builtin"));
    QCOMPARE(WasapiManager::resolveMicTarget("", "gone", connected), std::string());
}

void WasapiManagerTest::micPrefersTheChosenDeviceWhileConnected() {
    const std::vector<MicInputDevice> connected = {{"builtin", "Built-in", DeviceType::Analog},
                                                   {"usb_mic", "USB", DeviceType::Usb}};
    QCOMPARE(WasapiManager::resolveMicTarget("usb_mic", "builtin", connected),
             std::string("usb_mic"));
    // Unplugged: the default stands in until it returns.
    QCOMPARE(WasapiManager::resolveMicTarget("usb_mic", "builtin", {connected[0]}),
             std::string("builtin"));
}

// Capturing a Bluetooth headset's microphone switches it to its headset profile and
// ruins its playback; it is used only when asked for by name.
void WasapiManagerTest::micLeavesABluetoothDefaultAlone() {
    const std::vector<MicInputDevice> connected = {
        {"bt", "Headset", DeviceType::Bluetooth}, {"builtin", "Built-in", DeviceType::Analog}};
    QCOMPARE(WasapiManager::resolveMicTarget("", "bt", connected), std::string());
    QCOMPARE(WasapiManager::resolveMicTarget("bt", "builtin", connected), std::string("bt"));
}

namespace {
AudioDevice output(const char* name, DeviceType type) {
    AudioDevice dev;
    dev.name = name;
    dev.description = name;
    dev.type = type;
    return dev;
}
}  // namespace

// The machine this was written on: S/PDIF to the headset base station as the default,
// a USB headset, a monitor over HDMI, onboard analog and a USB microphone's jack.
void WasapiManagerTest::automaticProcessingPrefersASpareHdmi() {
    const std::vector<AudioDevice> outputs = {
        output("usb_headset", DeviceType::Usb), output("mic_jack", DeviceType::Usb),
        output("monitor", DeviceType::Hdmi), output("spdif", DeviceType::Spdif),
        output("speakers", DeviceType::Analog)};
    QCOMPARE(WasapiManager::pickProcessingDevice(outputs, "spdif", {}, {}, ""),
             std::string("monitor"));
    // Never the default, whatever its type.
    QCOMPARE(WasapiManager::pickProcessingDevice({output("spdif", DeviceType::Spdif)}, "spdif",
                                                 {}, {}, ""),
             std::string());
}

void WasapiManagerTest::automaticProcessingAvoidsWhatIsHeard() {
    const std::vector<AudioDevice> outputs = {
        output("bt", DeviceType::Bluetooth), output("monitor", DeviceType::Hdmi),
        output("spdif", DeviceType::Spdif), output("speakers", DeviceType::Analog),
        output("usb", DeviceType::Usb)};
    // A channel plays on the monitor; a game chose S/PDIF itself: next in line.
    QCOMPARE(WasapiManager::pickProcessingDevice(outputs, "usb", {"monitor"}, {"spdif"}, ""),
             std::string("speakers"));
    // Bluetooth never, even as the last one left.
    QCOMPARE(WasapiManager::pickProcessingDevice(outputs, "usb", {"monitor", "speakers"},
                                                 {"spdif"}, ""),
             std::string());
}

// A better output appearing later (a monitor waking up) must not move every
// application again.
void WasapiManagerTest::automaticProcessingKeepsItsPick() {
    const std::vector<AudioDevice> outputs = {output("monitor", DeviceType::Hdmi),
                                              output("speakers", DeviceType::Analog),
                                              output("usb", DeviceType::Usb)};
    QCOMPARE(WasapiManager::pickProcessingDevice(outputs, "usb", {}, {}, "speakers"),
             std::string("speakers"));
    // Unless it no longer qualifies.
    QCOMPARE(WasapiManager::pickProcessingDevice(outputs, "speakers", {}, {}, "speakers"),
             std::string("monitor"));
}

void WasapiManagerTest::automaticProcessingCanFindNothing() {
    QCOMPARE(WasapiManager::pickProcessingDevice({}, "", {}, {}, ""), std::string());
    QCOMPARE(WasapiManager::pickProcessingDevice({output("only", DeviceType::Analog)}, "only", {},
                                                 {}, "only"),
             std::string());
}

QTEST_GUILESS_MAIN(WasapiManagerTest)
#include "WasapiManagerTest.moc"
