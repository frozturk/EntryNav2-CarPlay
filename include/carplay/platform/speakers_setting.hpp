#ifndef CARPLAY_PLATFORM_SPEAKERS_SETTING_HPP
#define CARPLAY_PLATFORM_SPEAKERS_SETTING_HPP

// Whether CarPlay's sound is played by the car itself ("Car speakers"). One answer for carplayd,
// which sets its audio up from it at start, and for the iDrive plugin, which shows it in the menu.

#include <string>

#include "carplay/platform/file_util.hpp"
#include "carplay/platform/service_contract.hpp"

namespace carplay {
namespace platform {

enum SpeakersSetting {
    kSpeakersOff = 0,     // the iPhone keeps its sound on the car's Bluetooth
    kSpeakersTicked = 1,  // menu "Car speakers"
    // Menu "Wireless dongle" with "Car speakers" unticked. A dongle is the CarPlay accessory for the
    // iPhone and sends calls and music through CarPlay only, whatever we offer: with the sound left
    // on Bluetooth a call was silent and the other person heard a growl (car log of 2026-12-24).
    kSpeakersForDongle = 2
};

inline SpeakersSetting carSpeakersSetting(const std::string& data_dir) {
    if (pathExists(joinPath(data_dir, contract::kSpeakersFlagName))) {
        return kSpeakersTicked;
    }
    if (pathExists(joinPath(data_dir, contract::kDongleFlagName)) &&
        !pathExists(joinPath(data_dir, contract::kSpeakersRefusedName))) {
        return kSpeakersForDongle;
    }
    return kSpeakersOff;
}

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_SPEAKERS_SETTING_HPP
