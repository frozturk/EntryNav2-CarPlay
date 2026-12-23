#include "carplay/platform/bt_music_release.hpp"

#include <string.h>

#include <string>

#include "carplay/platform/log.hpp"
#include "carplay/platform/net_compat.hpp"

namespace carplay {
namespace platform {

const uint64_t BtMusicPolicy::kMusic;
const int BtMusicPolicy::kMaxDrops;
const int64_t BtMusicPolicy::kOursMs;
const int64_t BtMusicPolicy::kGiveBackMs;

BtMusicPolicy::BtMusicPolicy()
    : wanted_(false), ask_(false), dropped_(false), drops_(0), asked_ms_(-1), unwanted_ms_(0) {
    memset(addr_, 0, sizeof(addr_));
}

void BtMusicPolicy::setWanted(bool wanted, int64_t now_ms) {
    if (wanted == wanted_) {
        return;
    }
    wanted_ = wanted;
    if (wanted) {
        drops_ = 0;
        ask_ = !dropped_;
    } else {
        ask_ = false;
        unwanted_ms_ = now_ms;
    }
}

void BtMusicPolicy::onConnected(uint64_t function, uint8_t instance, uint8_t status) {
    if (instance != 0U || (function & kMusic) == 0U || (status & 0x7fU) != 0U) {
        return;
    }
    dropped_ = false;  // connected by the phone, the car or us: nothing left to give back
    ask_ = wanted_;
}

bool BtMusicPolicy::onDisconnected(uint64_t function, uint8_t instance, uint8_t status,
                                   const uint8_t* addr6, int64_t now_ms) {
    if (instance != 0U || (function & kMusic) == 0U || (status & 0x7fU) != 0U || addr6 == NULL ||
        asked_ms_ < 0 || now_ms - asked_ms_ > kOursMs) {
        return false;
    }
    asked_ms_ = -1;
    memcpy(addr_, addr6, sizeof(addr_));
    dropped_ = true;
    return true;
}

BtMusicPolicy::Action BtMusicPolicy::next(int64_t now_ms, bool leaving) {
    if (ask_) {
        ask_ = false;
        if (drops_ < kMaxDrops) {
            ++drops_;
            asked_ms_ = now_ms;
            return kDisconnect;
        }
    }
    if (!wanted_ && dropped_ && (leaving || now_ms - unwanted_ms_ >= kGiveBackMs)) {
        dropped_ = false;
        return kConnect;
    }
    return kNone;
}

namespace {
const int kBusSystem = 1;
const int kTypeByte = 'y';
const int kTypeUint64 = 't';
const int kTypeArray = 'a';
const int kNotYetHandled = 1;
const int kTurnMs = 200;
const int kReplyMs = 1000;
const int64_t kLastDropWaitMs = 1000;  // stopping right after a request: wait for its report
}  // namespace

BtMusicRelease::BtMusicRelease(const DbusApi* api_override)
    : api_override_(api_override),
      api_(),
      conn_(NULL),
      policy_(),
      mu_(),
      wanted_(false),
      stopping_(false),
      finished_(false),
      release_gen_(0U),
      thread_() {}

BtMusicRelease::~BtMusicRelease() {
    stop();
}

void BtMusicRelease::release() {
    {
        LockGuard g(mu_);
        wanted_ = true;
        ++release_gen_;
        if (thread_.running() && !finished_) {
            return;
        }
    }
    thread_.join();  // one that gave up (no bus): try again for this session
    {
        LockGuard g(mu_);
        finished_ = false;
    }
    if (!thread_.start(&BtMusicRelease::threadMain, this)) {
        CARPLAY_LOG_WARN("bt_music", "no thread: the car's Bluetooth music stays connected");
    }
}

void BtMusicRelease::giveBack() {
    LockGuard g(mu_);
    wanted_ = false;
}

void BtMusicRelease::stop() {
    {
        LockGuard g(mu_);
        wanted_ = false;
        stopping_ = true;
    }
    thread_.join();
    LockGuard g(mu_);
    stopping_ = false;
}

void BtMusicRelease::threadMain(void* arg) {
    BtMusicRelease* self = static_cast<BtMusicRelease*>(arg);
    for (;;) {
        uint64_t gen;
        {
            LockGuard g(self->mu_);
            gen = self->release_gen_;
        }
        self->run();
        LockGuard g(self->mu_);
        if (self->stopping_ || self->release_gen_ == gen) {
            self->finished_ = true;
            return;
        }
    }
}

int BtMusicRelease::onMessage(DbusConnection* /*conn*/, DbusMessage* msg, void* arg) {
    static_cast<BtMusicRelease*>(arg)->handle(msg);
    return kNotYetHandled;
}

void BtMusicRelease::handle(DbusMessage* msg) {
    const bool up = api_.message_is_signal(msg, kAlpsDbusDmInterface, "BtApplDeviceConnectInd") != 0;
    if ((!up && !api_.message_is_signal(msg, kAlpsDbusDmInterface, "BtApplDeviceDisconnectInd")) ||
        !api_.message_has_signature(msg, up ? "yayty" : "yayyty")) {
        return;
    }
    DbusMessageIterRaw it;
    DbusMessageIterRaw arr;
    memset(&it, 0, sizeof(it));
    memset(&arr, 0, sizeof(arr));
    if (!api_.message_iter_init(msg, &it)) {
        return;
    }
    uint8_t status = 0;
    api_.message_iter_get_basic(&it, &status);
    api_.message_iter_next(&it);
    const uint8_t* addr = NULL;
    int len = 0;
    api_.message_iter_recurse(&it, &arr);
    api_.message_iter_get_fixed_array(&arr, &addr, &len);
    if (addr == NULL || len != 6) {
        return;
    }
    api_.message_iter_next(&it);
    uint8_t reason = 0;
    if (!up) {
        api_.message_iter_get_basic(&it, &reason);
        api_.message_iter_next(&it);
    }
    uint64_t function = 0;
    uint8_t instance = 0;
    api_.message_iter_get_basic(&it, &function);
    api_.message_iter_next(&it);
    api_.message_iter_get_basic(&it, &instance);

    // No address in the log. Function 1 is a serial link, 2 calls, 4 music.
    CARPLAY_LOG_INFO("bt_music", "car Bluetooth: function %llu inst %u %s (status %u, reason %u)",
                     static_cast<unsigned long long>(function), static_cast<unsigned>(instance),
                     up ? "connected" : "disconnected", static_cast<unsigned>(status),
                     static_cast<unsigned>(reason));
    if (up) {
        policy_.onConnected(function, instance, status);
    } else if (policy_.onDisconnected(function, instance, status, addr, monotonicMillis())) {
        CARPLAY_LOG_INFO("bt_music", "Bluetooth music dropped while CarPlay plays on the car's speakers");
    }
}

bool BtMusicRelease::send(BtMusicPolicy::Action action) {
    const bool connect = action == BtMusicPolicy::kConnect;
    DbusMessage* m = api_.message_new_method_call(
        kAlpsDbusService, kAlpsDbusPath, kAlpsDbusDmInterface,
        connect ? "BtApplDeviceConnectReq" : "BtApplDeviceDisconnectReq");
    if (m == NULL) {
        return false;
    }
    DbusMessageIterRaw it;
    memset(&it, 0, sizeof(it));
    api_.message_iter_init_append(m, &it);
    bool ok = true;
    if (connect) {
        DbusMessageIterRaw arr;
        memset(&arr, 0, sizeof(arr));
        const uint8_t* addr = policy_.address();
        ok = api_.message_iter_open_container(&it, kTypeArray, "y", &arr) != 0;
        if (ok) {
            ok = api_.message_iter_append_fixed_array(&arr, kTypeByte, &addr, 6) != 0;
            ok = api_.message_iter_close_container(&it, &arr) != 0 && ok;
        }
    }
    const uint64_t function = BtMusicPolicy::kMusic;
    const uint8_t instance = 0U;
    ok = ok && api_.message_iter_append_basic(&it, kTypeUint64, &function) != 0 &&
         api_.message_iter_append_basic(&it, kTypeByte, &instance) != 0;
    if (!ok) {
        api_.message_unref(m);
        CARPLAY_LOG_WARN("bt_music", "Bluetooth music request not sent");
        return false;
    }
    // With a reply, so that a refusal shows in the log. No reply at all may still have worked.
    DbusErrorRaw err;
    memset(&err, 0, sizeof(err));
    api_.error_init(&err);
    DbusMessage* reply = api_.connection_send_with_reply_and_block(conn_, m, kReplyMs, &err);
    api_.message_unref(m);
    CARPLAY_LOG_INFO("bt_music", "asked the car to %s Bluetooth music: %s%s%s",
                     connect ? "connect" : "disconnect",
                     reply != NULL ? "accepted" : (err.name != NULL ? err.name : "no reply"),
                     err.message != NULL ? ": " : "", err.message != NULL ? err.message : "");
    if (reply != NULL) {
        api_.message_unref(reply);
    }
    api_.error_free(&err);
    return true;
}

void BtMusicRelease::run() {
    policy_ = BtMusicPolicy();
    void* lib = NULL;
    std::string error;
    if (api_override_ != NULL) {
        api_ = *api_override_;
    } else if (!loadDbusApi(api_, &lib, NULL, &error)) {
        CARPLAY_LOG_WARN("bt_music", "no D-Bus (%s): Bluetooth music stays connected", error.c_str());
        return;
    }
    DbusErrorRaw err;
    memset(&err, 0, sizeof(err));
    api_.error_init(&err);
    api_.threads_init_default();
    conn_ = api_.bus_get_private(kBusSystem, &err);
    bool ready = conn_ != NULL;
    bool filter = false;
    if (ready) {
        api_.connection_set_exit_on_disconnect(conn_, 0U);
        filter = api_.connection_add_filter(conn_, &BtMusicRelease::onMessage, this, NULL) != 0;
        const std::string rule = std::string("type='signal',sender='") + kAlpsDbusService +
                                 "',path='" + kAlpsDbusPath + "',interface='" + kAlpsDbusDmInterface + "'";
        api_.bus_add_match(conn_, rule.c_str(), &err);
        ready = filter && !api_.error_is_set(&err);
    }
    if (!ready) {
        CARPLAY_LOG_WARN("bt_music", "system bus: %s: Bluetooth music stays connected",
                         err.message != NULL ? err.message : "not available");
    }
    api_.error_free(&err);

    int64_t leave_at = -1;
    int64_t last_drop = -1;
    while (ready) {
        bool stopping;
        {
            LockGuard g(mu_);
            policy_.setWanted(wanted_, monotonicMillis());
            stopping = stopping_;
        }
        const int64_t now = monotonicMillis();
        if (stopping && leave_at < 0) {
            // A request just sent may still be reported: only then is there something to give back.
            leave_at = (last_drop >= 0 && !policy_.dropped()) ? last_drop + kLastDropWaitMs : now;
        }
        const BtMusicPolicy::Action action = policy_.next(now, stopping);
        if (action != BtMusicPolicy::kNone) {
            const bool sent = send(action);
            if (action == BtMusicPolicy::kDisconnect && sent) {
                last_drop = now;
            } else if (action == BtMusicPolicy::kConnect && stopping) {
                leave_at = now;
            }
        }
        const bool done = stopping && now >= leave_at && !policy_.dropped();
        if (!api_.connection_read_write_dispatch(conn_, done ? 0 : kTurnMs)) {
            CARPLAY_LOG_WARN("bt_music", "system bus closed");
            break;
        }
        if (done && !policy_.dropped()) {
            break;
        }
    }

    if (conn_ != NULL) {
        if (filter) {
            api_.connection_remove_filter(conn_, &BtMusicRelease::onMessage, this);
        }
        api_.connection_close(conn_);
        api_.connection_unref(conn_);
        conn_ = NULL;
    }
    if (lib != NULL) {
        unloadDbusLibrary(lib);
    }
}

}  // namespace platform
}  // namespace carplay
