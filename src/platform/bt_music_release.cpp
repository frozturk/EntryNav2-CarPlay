#include "carplay/platform/bt_music_release.hpp"

#include <string.h>

#include <string>

#include "carplay/platform/log.hpp"

namespace carplay {
namespace platform {

namespace {
const int kBusSystem = 1;
const int kReplyMs = 1000;
}  // namespace

BtMusicRelease::BtMusicRelease(const DbusApi* api_override)
    : api_override_(api_override), mu_(), pending_(false), running_(false), thread_() {}

BtMusicRelease::~BtMusicRelease() {
    stop();
}

void BtMusicRelease::release() {
    {
        LockGuard g(mu_);
        pending_ = true;
        if (running_) {
            return;  // it looks again before it ends
        }
        running_ = true;
    }
    thread_.join();
    if (!thread_.start(&BtMusicRelease::threadMain, this)) {
        LockGuard g(mu_);
        pending_ = false;
        running_ = false;
        CARPLAY_LOG_WARN("bt_music", "no thread: the car's Bluetooth stays connected");
    }
}

void BtMusicRelease::stop() {
    thread_.join();
}

void BtMusicRelease::threadMain(void* arg) {
    BtMusicRelease* self = static_cast<BtMusicRelease*>(arg);
    for (;;) {
        {
            LockGuard g(self->mu_);
            if (!self->pending_) {
                self->running_ = false;
                return;
            }
            self->pending_ = false;
        }
        self->run();
    }
}

void BtMusicRelease::run() {
    DbusApi api;
    void* lib = NULL;
    std::string error;
    if (api_override_ != NULL) {
        api = *api_override_;
    } else if (!loadDbusApi(api, &lib, NULL, &error)) {
        CARPLAY_LOG_WARN("bt_music", "no D-Bus (%s): Bluetooth stays connected", error.c_str());
        return;
    }
    DbusErrorRaw err;
    memset(&err, 0, sizeof(err));
    api.error_init(&err);
    api.threads_init_default();
    DbusConnection* conn = api.bus_get_private(kBusSystem, &err);
    if (conn == NULL) {
        CARPLAY_LOG_WARN("bt_music", "system bus: %s: Bluetooth stays connected",
                         err.message != NULL ? err.message : "not available");
    } else {
        api.connection_set_exit_on_disconnect(conn, 0U);
        DbusMessage* m = api.message_new_method_call(
            kAlpsDbusService, kAlpsDbusPath, kAlpsDbusDmInterface, "BtApplDevDisconnectAllReq");
        if (m != NULL) {
            DbusMessage* reply = api.connection_send_with_reply_and_block(conn, m, kReplyMs, &err);
            api.message_unref(m);
            CARPLAY_LOG_INFO("bt_music", "asked the car to drop the phone's Bluetooth once: %s%s%s",
                             reply != NULL ? "accepted" : (err.name != NULL ? err.name : "no reply"),
                             err.message != NULL ? ": " : "", err.message != NULL ? err.message : "");
            if (reply != NULL) {
                api.message_unref(reply);
            }
        }
        api.connection_close(conn);
        api.connection_unref(conn);
    }
    api.error_free(&err);
    if (lib != NULL) {
        unloadDbusLibrary(lib);
    }
}

}  // namespace platform
}  // namespace carplay
