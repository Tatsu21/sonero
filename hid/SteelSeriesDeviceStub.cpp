// SteelSeriesDevice where there is no hidraw: the base station is reported as absent,
// so the Devices page leaves its card out. A Windows implementation would talk to the
// same interface through the HID class driver (HidD_* / overlapped ReadFile); the
// protocol in SteelSeriesDevice.h would not change.
#include "hid/SteelSeriesDevice.h"

namespace sonar::hid {

SteelSeriesDevice::~SteelSeriesDevice() { close(); }

std::string SteelSeriesDevice::findControlPath() { return {}; }

ProbeResult SteelSeriesDevice::probe() { return {}; }

bool SteelSeriesDevice::open() { return false; }

void SteelSeriesDevice::close() { fd_ = -1; }

BatteryStatus SteelSeriesDevice::readBattery() { return {}; }

bool SteelSeriesDevice::writeReport(const std::vector<std::uint8_t>&) { return false; }

int SteelSeriesDevice::readReport(std::uint8_t*, std::size_t, int) { return -1; }

}  // namespace sonar::hid
