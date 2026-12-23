#ifndef CARPLAY_PLATFORM_BT_MUSIC_RELEASE_HPP
#define CARPLAY_PLATFORM_BT_MUSIC_RELEASE_HPP

// Issue #47: with "Car speakers" on, iDrive still had the phone as its Bluetooth music player. The
// radio panel's previous/next keys also go to iDrive, which then steered a player whose sound
// channel CarPlay had taken; MediaManagementServer and vmostAuxInBT aborted and the unit restarted.
// The iPhone asks for the way out itself ("disableBluetooth" at the start of a session). Only the
// music link is dropped: calls, phone book and BMW Apps stay connected. It is connected again when
// the session is over.

#include <stdint.h>

#include "carplay/platform/alps_spp.hpp"
#include "carplay/platform/thread.hpp"

namespace carplay {
namespace platform {

/// What to ask of the car's Bluetooth stack, and when. No I/O; times are monotonic ms.
class BtMusicPolicy {
public:
    enum Action { kNone, kDisconnect, kConnect };
    static const uint64_t kMusic = 4U;        // function bit of the ALPS stack (2 calls, 1 SPP)
    static const int kMaxDrops = 3;           // per session: never fight a phone that insists
    static const int64_t kOursMs = 5000;      // a drop this soon after our request is ours
    static const int64_t kGiveBackMs = 3000;  // a session that comes right back keeps it dropped

    BtMusicPolicy();
    void setWanted(bool wanted, int64_t now_ms);
    void onConnected(uint64_t function, uint8_t instance, uint8_t status);
    /// True when this was the music link dropped by our request.
    bool onDisconnected(uint64_t function, uint8_t instance, uint8_t status,
                        const uint8_t* addr6, int64_t now_ms);
    /// The next request to send now. `leaving`: do not wait before giving the link back.
    Action next(int64_t now_ms, bool leaving);
    const uint8_t* address() const { return addr_; }
    bool dropped() const { return dropped_; }

private:
    bool wanted_;
    bool ask_;      // a disconnect is due
    bool dropped_;  // we took the link: it is ours to give back
    int drops_;
    int64_t asked_ms_;
    int64_t unwanted_ms_;
    uint8_t addr_[6];
};

/// Runs the policy on its own thread and system bus connection. All methods: one caller thread.
class BtMusicRelease {
public:
    explicit BtMusicRelease(const DbusApi* api_override = NULL);
    ~BtMusicRelease();
    void release();   // a session with its sound on the car's speakers runs
    void giveBack();  // it is over
    void stop();      // gives back at once and joins
    void setApiForTest(const DbusApi* api) { api_override_ = api; }

private:
    BtMusicRelease(const BtMusicRelease&);
    BtMusicRelease& operator=(const BtMusicRelease&);
    static void threadMain(void* arg);
    static int onMessage(DbusConnection* conn, DbusMessage* msg, void* arg);
    void run();
    void handle(DbusMessage* msg);
    bool send(BtMusicPolicy::Action action);

    const DbusApi* api_override_;
    DbusApi api_;
    DbusConnection* conn_;
    BtMusicPolicy policy_;  // worker thread only
    Mutex mu_;
    bool wanted_;           // under mu_
    bool stopping_;         // under mu_
    bool finished_;         // under mu_
    uint64_t release_gen_;  // under mu_
    Thread thread_;
};

}  // namespace platform
}  // namespace carplay

#endif
