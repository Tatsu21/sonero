#include <QtTest>

#include "audio/CardProfiles.h"
#include "audio/PipeWireManager.h"

using sonar::audio::BackendState;
using sonar::audio::PipeWireManager;

// These tests exercise the lifecycle state machine. They are written to be
// environment-tolerant: whether or not a PipeWire daemon is reachable,
// initialize() must resolve to a *definite* state and shutdown() must reset it.
class PipeWireManagerTest : public QObject {
    Q_OBJECT

private slots:
    void initialStateIsUninitialized();
    void backendNameIsPipeWire();
    void initializeYieldsDefiniteState();
    void shutdownResetsState();
    void doubleInitializeIsIdempotent();
    void virtualSinkNamesAreDerivedFromChannel();
    void micFollowsTheDefaultWhenNothingIsChosen();
    void micPrefersTheChosenDeviceWhileConnected();
    void micLeavesABluetoothDefaultAlone();
    void inactiveOutputsFindSpdifBehindAnalog();
    void inactiveOutputsSkipWhatIsNotThere();
};

void PipeWireManagerTest::initialStateIsUninitialized() {
    PipeWireManager manager;
    QVERIFY(manager.state() == BackendState::Uninitialized);
    QVERIFY(!manager.isAvailable());
}

void PipeWireManagerTest::backendNameIsPipeWire() {
    PipeWireManager manager;
    QVERIFY(manager.name() == "PipeWire");
}

void PipeWireManagerTest::initializeYieldsDefiniteState() {
    PipeWireManager manager;
    manager.initialize();

    const BackendState state = manager.state();
    QVERIFY(state == BackendState::Available || state == BackendState::Unavailable);
    // isAvailable() must be consistent with state().
    QVERIFY(manager.isAvailable() == (state == BackendState::Available));

    manager.shutdown();
}

void PipeWireManagerTest::shutdownResetsState() {
    PipeWireManager manager;
    manager.initialize();
    manager.shutdown();
    QVERIFY(manager.state() == BackendState::Uninitialized);
    QVERIFY(!manager.isAvailable());
}

void PipeWireManagerTest::doubleInitializeIsIdempotent() {
    PipeWireManager manager;
    const bool first = manager.initialize();
    const BackendState afterFirst = manager.state();
    const bool second = manager.initialize();

    QVERIFY(first == second);
    QVERIFY(manager.state() == afterFirst);

    manager.shutdown();
}

void PipeWireManagerTest::virtualSinkNamesAreDerivedFromChannel() {
    using sonar::audio::ChannelId;
    QCOMPARE(QString::fromStdString(PipeWireManager::nodeNameFor(ChannelId::Game)),
             QStringLiteral("sonero_game"));
    QCOMPARE(QString::fromStdString(PipeWireManager::nodeNameFor(ChannelId::Microphone)),
             QStringLiteral("sonero_microphone"));
}

void PipeWireManagerTest::micFollowsTheDefaultWhenNothingIsChosen() {
    const std::vector<std::string> connected{"usb_mic", "builtin"};
    QCOMPARE(PipeWireManager::resolveMicTarget("", "builtin", connected), std::string("builtin"));
    // A stale default, announced before or after its device, is not a target.
    QCOMPARE(PipeWireManager::resolveMicTarget("", "gone", connected), std::string());
}

void PipeWireManagerTest::micPrefersTheChosenDeviceWhileConnected() {
    const std::vector<std::string> connected{"usb_mic", "builtin"};
    QCOMPARE(PipeWireManager::resolveMicTarget("usb_mic", "builtin", connected),
             std::string("usb_mic"));
    // Unplugged: the default stands in until it returns.
    QCOMPARE(PipeWireManager::resolveMicTarget("usb_mic", "builtin", {"builtin"}),
             std::string("builtin"));
}

void PipeWireManagerTest::micLeavesABluetoothDefaultAlone() {
    const std::vector<std::string> connected{"bluez_input.headset", "builtin"};
    QCOMPARE(PipeWireManager::resolveMicTarget("", "bluez_input.headset", connected),
             std::string());
    // Asked for by name, it is what was asked for.
    QCOMPARE(PipeWireManager::resolveMicTarget("bluez_input.headset", "builtin", connected),
             std::string("bluez_input.headset"));
}

// Profiles as an ALC897 board reports them.
static const std::vector<sonar::audio::CardProfile> kOnboard{
    {0, "off", "Off", 0, true},
    {1, "output:analog-stereo+input:analog-stereo", "Analog Stereo Duplex", 6565, true},
    {2, "output:analog-stereo", "Analog Stereo Output", 6500, true},
    {3, "output:iec958-stereo+input:analog-stereo",
     "Digital Stereo (IEC958) Output + Analog Stereo Input", 5565, true},
    {4, "output:iec958-stereo", "Digital Stereo (IEC958) Output", 5500, true},
    {7, "output:analog-surround-51+input:analog-stereo",
     "Analog Surround 5.1 Output + Analog Stereo Input", 1365, true},
    {18, "pro-audio", "Pro Audio", 1, true},
};

void PipeWireManagerTest::inactiveOutputsFindSpdifBehindAnalog() {
    using namespace sonar::audio;
    const std::string card = "alsa_card.pci-0000_00_1f.3";
    auto found = inactiveOutputsOf(card, "Built-in Audio", kOnboard, 1);
    QCOMPARE(found.size(), std::size_t{1});
    QCOMPARE(found[0].profileIndex, 3u);  // keeps the microphone
    QCOMPARE(found[0].name, std::string("alsa_output.pci-0000_00_1f.3.iec958-stereo"));
    QCOMPARE(found[0].description, std::string("Built-in Audio Digital Stereo (IEC958)"));
    QVERIFY(found[0].type == DeviceType::Spdif);

    QCOMPARE(inactiveOutputsOf(card, "", kOnboard, 2).at(0).profileIndex, 4u);  // no input before
    QCOMPARE(inactiveOutputsOf(card, "", kOnboard, 3).at(0).profileIndex, 1u);  // and back
    QCOMPARE(inactiveOutputsOf(card, "", kOnboard, 7).size(), std::size_t{1});  // analog is on
    QCOMPARE(inactiveOutputsOf(card, "", kOnboard, 0).size(), std::size_t{2});
}

void PipeWireManagerTest::inactiveOutputsSkipWhatIsNotThere() {
    using namespace sonar::audio;
    QVERIFY(inactiveOutputsOf("alsa_card.pci-0", "", kOnboard, 18).empty());  // Pro Audio
    // USB headsets advertise an S/PDIF output they do not have.
    QVERIFY(inactiveOutputsOf("alsa_card.usb-Headset-00", "", kOnboard, 1).empty());
    // An HDMI port with nothing plugged in.
    QVERIFY(inactiveOutputsOf("alsa_card.pci-1", "",
                              {{1, "output:hdmi-stereo", "Digital Stereo (HDMI) Output", 5900, false},
                               {3, "output:hdmi-stereo-extra2",
                                "Digital Stereo (HDMI 3) Output", 5700, true}},
                              3).empty());
}

QTEST_GUILESS_MAIN(PipeWireManagerTest)
#include "PipeWireManagerTest.moc"
