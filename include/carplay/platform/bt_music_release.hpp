#ifndef CARPLAY_PLATFORM_BT_MUSIC_RELEASE_HPP
#define CARPLAY_PLATFORM_BT_MUSIC_RELEASE_HPP

// Issues #47, #51: iDrive plays the phone's music over Bluetooth when CarPlay takes the car's
// speakers. BMW's player (vmostAuxInBT, MediaManagementServer) then aborts and the unit restarts.
// The iPhone asks for the way out itself ("disableBluetooth" at the start of a session). The ALPS
// stack refuses to drop the music link alone (BtApplDeviceDisconnectReq takes only the functions
// serial, phone book and messages: car, 2026-12-23), so every Bluetooth link is dropped once. The
// phone connects again by itself within about 15 s, with iDrive's player no longer the source.

#include <stdint.h>

#include "carplay/platform/alps_spp.hpp"
#include "carplay/platform/thread.hpp"

namespace carplay {
namespace platform {

/// Sends the request on its own thread and system bus connection. All methods: one caller thread.
class BtMusicRelease {
public:
    explicit BtMusicRelease(const DbusApi* api_override = NULL);
    ~BtMusicRelease();
    void release();  // a session with its sound on the car's speakers starts: ask once
    void stop();     // waits for a request under way
    void setApiForTest(const DbusApi* api) { api_override_ = api; }

private:
    BtMusicRelease(const BtMusicRelease&);
    BtMusicRelease& operator=(const BtMusicRelease&);
    static void threadMain(void* arg);
    void run();

    const DbusApi* api_override_;
    Mutex mu_;
    bool pending_;  // under mu_
    bool running_;  // under mu_
    Thread thread_;
};

}  // namespace platform
}  // namespace carplay

#endif
