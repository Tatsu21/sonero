#include "audio/CardProfiles.h"

#include <algorithm>
#include <map>
#include <string_view>

namespace sonar::audio {

namespace {

constexpr std::string_view kCardPrefix = "alsa_card.";

// "output:a+input:b" split into its output and input mappings.
struct Mappings {
    std::vector<std::string> outputs;
    std::vector<std::string> inputs;
};

Mappings mappingsOf(const std::string& profile) {
    constexpr std::string_view kOutput = "output:";
    constexpr std::string_view kInput = "input:";
    Mappings out;
    std::size_t start = 0;
    while (start <= profile.size()) {
        const std::size_t end = std::min(profile.find('+', start), profile.size());
        const std::string part = profile.substr(start, end - start);
        if (part.starts_with(kOutput)) out.outputs.push_back(part.substr(kOutput.size()));
        if (part.starts_with(kInput)) out.inputs.push_back(part.substr(kInput.size()));
        start = end + 1;
    }
    return out;
}

// The physical jack behind a mapping: every analog layout is one, every S/PDIF encoding
// is one, and each HDMI port is its own.
std::string jackOf(const std::string& mapping) {
    if (mapping.starts_with("analog")) return "analog";
    if (mapping.starts_with("iec958")) return "iec958";
    return mapping;
}

bool isStereoOutput(const std::string& mapping) {
    return mapping == "analog-stereo" || mapping == "iec958-stereo" ||
           mapping.starts_with("hdmi-stereo");
}

DeviceType typeOf(const std::string& mapping, bool usb) {
    if (mapping.starts_with("iec958")) return DeviceType::Spdif;
    if (mapping.starts_with("hdmi")) return DeviceType::Hdmi;
    return usb ? DeviceType::Usb : DeviceType::Analog;
}

}  // namespace

std::vector<InactiveOutput> inactiveOutputsOf(const std::string& cardName,
                                              const std::string& cardDescription,
                                              const std::vector<CardProfile>& profiles,
                                              std::uint32_t activeIndex) {
    const auto active = std::find_if(profiles.begin(), profiles.end(), [&](const CardProfile& p) {
        return p.index == activeIndex;
    });
    // Pro Audio exposes every jack raw; someone who chose it does not want it undone.
    if (!cardName.starts_with(kCardPrefix) || active == profiles.end() ||
        active->name == "pro-audio") {
        return {};
    }
    const std::string suffix = cardName.substr(kCardPrefix.size());
    const bool usb = suffix.starts_with("usb-");
    const Mappings current = mappingsOf(active->name);

    // The best profile per mapping: one that keeps the card's inputs as they are, so the
    // microphone does not go away with the switch, then the highest priority.
    std::map<std::string, const CardProfile*> best;
    const auto keepsInputs = [&](const CardProfile& p) {
        return mappingsOf(p.name).inputs == current.inputs;
    };
    for (const CardProfile& profile : profiles) {
        const Mappings m = mappingsOf(profile.name);
        if (!profile.available || m.outputs.size() != 1 || !isStereoOutput(m.outputs[0])) continue;
        const std::string& mapping = m.outputs[0];
        // The generic USB profile set gives nearly every headset and microphone an
        // S/PDIF output it does not have.
        if (usb && jackOf(mapping) == "iec958") continue;
        if (std::any_of(current.outputs.begin(), current.outputs.end(),
                        [&](const std::string& o) { return jackOf(o) == jackOf(mapping); })) {
            continue;
        }
        const CardProfile*& slot = best[mapping];
        if (slot == nullptr || (keepsInputs(profile) && !keepsInputs(*slot)) ||
            (keepsInputs(profile) == keepsInputs(*slot) && profile.priority > slot->priority)) {
            slot = &profile;
        }
    }

    std::vector<InactiveOutput> out;
    for (const auto& [mapping, profile] : best) {
        // Named as the sink will be: the output-only profile's label without "Output".
        std::string label = mapping;
        for (const CardProfile& p : profiles) {
            constexpr std::string_view kSuffix = " Output";
            if (p.name == "output:" + mapping && p.description.ends_with(kSuffix)) {
                label = p.description.substr(0, p.description.size() - kSuffix.size());
            }
        }
        InactiveOutput o;
        o.profileIndex = profile->index;
        o.name = "alsa_output." + suffix + "." + mapping;
        o.description = cardDescription + " " + label;
        o.type = typeOf(mapping, usb);
        out.push_back(std::move(o));
    }
    return out;
}

}  // namespace sonar::audio
