#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QList>
#include <QString>
#include <QWidget>

#include <memory>

#include "audio/DeviceFormat.h"
#include "hid/BatterySource.h"
#include "hid/SteelSeriesDevice.h"

class QComboBox;
class QLabel;
class QProgressBar;
class QTimer;
class QVBoxLayout;

namespace sonar::audio {
class IDeviceFormats;
class IDirectRouting;
class IAudioDevices;
struct AudioDevice;
struct InactiveOutput;
}  // namespace sonar::audio

namespace sonar::config {
class SettingsStore;
}

namespace sonar::ui {

class Notifier;

// One connected device's battery, as the tray menu shows it. Reported by
// DevicesPage, which already polls both sources (USB HID and BlueZ).
struct BatteryLevel {
    QString device;
    int percent = -1;
    bool charging = false;

    bool operator==(const BatteryLevel&) const = default;
};

// Every connected audio output, live, plus the SteelSeries Arctis Nova Pro base
// station's battery while it is connected.
class DevicesPage : public QWidget {
    Q_OBJECT

public:
    explicit DevicesPage(audio::IAudioDevices* devices = nullptr,
                         audio::IDeviceFormats* formats = nullptr,
                         config::SettingsStore* settings = nullptr, Notifier* notifier = nullptr,
                         QWidget* parent = nullptr);

    // The levels as of the last poll. The first poll runs inside the constructor,
    // before anyone can connect to batteriesChanged(), so listeners seed from this.
    [[nodiscard]] const QList<BatteryLevel>& batteries() const { return lastBatteries_; }

signals:
    // Emitted only when a level actually changes, so a listener can rebuild a
    // menu without doing it every 1.5 s poll.
    void batteriesChanged(const QList<BatteryLevel>& levels);
    // An output was switched on, and channels may have moved to it.
    void outputActivated();

private:
    // Rebuilds the connected-outputs list when the device set changes; keeps the
    // SteelSeries controls shown only while the base station is present.
    void syncDevices();
    void notifyDeviceChanges();  // diff the settled device list against knownDevices_
    void buildDeviceRow(QVBoxLayout* body, const audio::AudioDevice& dev);
    void buildInactiveRow(QVBoxLayout* body, const audio::InactiveOutput& output);
    void buildSteelSeriesControls(QVBoxLayout* parent);
    // Refreshes the row's badge and hands back the level it found, if any.
    std::optional<int> updateBtBattery(QLabel* label, const std::string& nodeName);
    // Low-battery notification for `key`, once per drain.
    void warnIfLow(const std::string& key, int percent, const QString& what);
    void publishBatteries(QList<BatteryLevel> levels);  // headset first, then Bluetooth

    void refresh();  // SteelSeries battery / status
    void buildFormatCard(QVBoxLayout* root);
    void syncFormatDevices();            // refill the ALSA-device selector
    void loadFormatForSelectedDevice();  // fill rate/depth for the chosen device
    void applyFormat();
    // Windows: the output applications are moved to so channels can process them —
    // picked automatically, with a manual choice under "Advanced".
    void buildProcessingCard(QVBoxLayout* root);
    void syncProcessingDevices();
    void showProcessingState();

    audio::IAudioDevices* devices_ = nullptr;
    audio::IDirectRouting* routing_ = nullptr;  // the same backend, where it offers it
    QComboBox* processingCombo_ = nullptr;
    QLabel* processingState_ = nullptr;
    QWidget* processingAdvanced_ = nullptr;  // the manual choice, folded away
    // IDirectRouting::kAutomatic, an endpoint chosen by hand, or empty: processing off.
    QString processingDevice_;
    audio::IDeviceFormats* formats_ = nullptr;
    config::SettingsStore* settings_ = nullptr;
    Notifier* notifier_ = nullptr;
    hid::SteelSeriesDevice device_;

    // Notification bookkeeping (avoid spamming; edge-triggered only).
    std::unordered_map<std::string, std::string> knownDevices_;  // name -> description
    std::unordered_map<std::string, std::string> pendingDevices_;  // awaiting settle
    QTimer* hotplugTimer_ = nullptr;  // debounces flapping outputs (HDMI on DPMS)
    bool devicesInitialized_ = false;                            // skip the first sync
    std::unordered_set<std::string> lowWarned_;  // batteries already warned about this drain

    QVBoxLayout* deviceListBody_ = nullptr;   // rows, one per connected output
    // Every way of learning a charge level, generic first (see hid/BatterySource.h).
    std::vector<std::unique_ptr<sonar::hid::IBatterySource>> batterySources_ =
        sonar::hid::defaultBatterySources();

    QWidget* steelSeriesCard_ = nullptr;      // battery (hidden when absent)
    std::uint64_t lastDevicesRev_ = ~0ULL;    // force the initial build
    QTimer* timer_ = nullptr;
    // Bluetooth outputs whose battery is polled each tick.
    struct BtBattery {
        QLabel* label;            // the row's "\U0001f50b 78%" badge
        std::string nodeName;     // PipeWire node.name; keys the BlueZ lookup
        std::string description;  // human name, for the tray menu
    };
    std::vector<BtBattery> btBatteries_;
    // Bluetooth outputs already switched to their best codec on connect (keyed by
    // node.name). Pruned when a device disappears so a reconnect re-applies.
    std::unordered_set<std::string> autoPreferredDevices_;

    QComboBox* formatDeviceCombo_ = nullptr;  // which ALSA output to format
    QComboBox* rateCombo_ = nullptr;
    QComboBox* depthCombo_ = nullptr;
    QLabel* formatStatus_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QProgressBar* headsetBar_ = nullptr;
    QLabel* headsetPct_ = nullptr;
    int headsetPercent_ = -1;        // last reading; -1 when the dock is absent
    bool headsetCharging_ = false;
    QList<BatteryLevel> lastBatteries_;  // what was last emitted, to skip no-ops
};

}  // namespace sonar::ui
