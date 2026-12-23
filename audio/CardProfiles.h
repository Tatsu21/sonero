#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "audio/IAudioDevices.h"

namespace sonar::audio {

// One ALSA card profile, as PipeWire enumerates it.
struct CardProfile {
    std::uint32_t index = 0;
    std::string name;         // "output:iec958-stereo+input:analog-stereo"
    std::string description;  // "Digital Stereo (IEC958) Output + Analog Stereo Input"
    std::int32_t priority = 0;
    bool available = true;    // false only when the card says "no" (nothing plugged in)
};

// The stereo outputs a card has but its active profile leaves out. A card exposes only
// the active profile's sinks, so an onboard S/PDIF jack does not exist in the graph
// while the analog one is on.
[[nodiscard]] std::vector<InactiveOutput> inactiveOutputsOf(
    const std::string& cardName, const std::string& cardDescription,
    const std::vector<CardProfile>& profiles, std::uint32_t activeIndex);

}  // namespace sonar::audio
