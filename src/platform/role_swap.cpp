#include "carplay/platform/role_swap.hpp"

#include <string.h>

#include "carplay/cdc_ncm.hpp"
#include "carplay/platform/file_util.hpp"
#include "carplay/platform/log.hpp"

#ifdef __linux__
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace carplay {
namespace platform {

namespace role_swap {

std::string readBootId(const std::string& path) {
    std::vector<uint8_t> raw;
    if (readFileBounded(path, 128U, raw) != kFileReadOk) {
        return std::string();
    }
    std::string s(raw.begin(), raw.end());
    while (!s.empty() && (s[s.size() - 1U] == '\n' || s[s.size() - 1U] == ' ')) {
        s.erase(s.size() - 1U);
    }
    return s;
}

uint8_t carPlayInterface(const std::string& data_dir, uint8_t def) {
    const std::string s = readBootId(joinPath(data_dir, kOptionsFile));  // trimmed file content
    if (s.size() == 7U && s.compare(0U, 6U, "iface=") == 0 && s[6] >= '0' && s[6] <= '9') {
        return static_cast<uint8_t>(s[6] - '0');
    }
    return def;
}

bool checkDisabled(const std::string& data_dir, const std::string& boot_id) {
    const std::string disabled = joinPath(data_dir, kDisabledFile);
    const std::string trial = joinPath(data_dir, kTrialFile);
    if (pathExists(trial) && (boot_id.empty() || readBootId(trial) != boot_id)) {
        const std::string reset = joinPath(data_dir, kResetFile);
        // Only if the restart could be recorded: otherwise a second one would not be noticed.
        if (!boot_id.empty() && !readBootId(trial).empty() && !pathExists(disabled) &&
            !pathExists(reset) && writeFileAtomic(reset, NULL, 0U)) {
            removeFile(trial);
            CARPLAY_LOG_WARN("role-swap",
                             "the head unit restarted in the first minute of the last USB role "
                             "swap; trying again, a second restart in a row turns it off");
            return false;
        }
        static const char kText[] =
            "The head unit restarted during a USB role swap. Delete this file to try again.\n";
        writeFileAtomic(disabled, reinterpret_cast<const uint8_t*>(kText), sizeof(kText) - 1U);
        removeFile(trial);
        removeFile(reset);
        return true;
    }
    return pathExists(disabled);
}

void markStable(const std::string& data_dir) {
    removeFile(joinPath(data_dir, kTrialFile));
    removeFile(joinPath(data_dir, kResetFile));
}

size_t iap2FirstPart(size_t len) {
    return (len > 0U && (len % 512U) == 0U) ? len - 1U : len;
}

size_t ntbPaddedLength(size_t len, size_t max_ntb) {
    return (len > 0U && (len % 512U) == 0U && len < max_ntb) ? len + 1U : len;
}

}  // namespace role_swap

namespace {

const char* const kTag = "role-swap";
const uint8_t kReqGetRoleSwap = 0x53U;
const unsigned kMaxFailedSwaps = 4U;
#ifdef __linux__
const unsigned kRetryDelayUs = 300000U;
#endif
const size_t kMaxBufferedIn = 256U;

// Addresses of the synthetic device as carplayd (here the "host" of the bridge) sees them.
const uint8_t kIapIn = 0x81U;
const uint8_t kIapOut = 0x01U;
const uint8_t kNcmNotify = 0x82U;
const uint8_t kNcmIn = 0x83U;
const uint8_t kNcmOut = 0x03U;

usb::EndpointDescriptor makeEndpoint(uint8_t address, uint8_t attributes, uint16_t packet) {
    usb::EndpointDescriptor e;
    e.address = address;
    e.attributes = attributes;
    e.max_packet_size = packet;
    return e;
}

usb::InterfaceDescriptor makeInterface(uint8_t number, uint8_t alt, uint8_t cls, uint8_t sub,
                                       uint8_t proto) {
    usb::InterfaceDescriptor i;
    i.number = number;
    i.alternate_setting = alt;
    i.interface_class = cls;
    i.interface_subclass = sub;
    i.interface_protocol = proto;
    return i;
}

/// The gadget of role_swap_helper.cpp, same interface numbers.
usb::ConfigurationDescriptor makeConfiguration() {
    usb::ConfigurationDescriptor c;
    c.configuration_value = 1U;
    c.num_interfaces = 3U;
    usb::InterfaceDescriptor iap =
        makeInterface(0U, 0U, usb::kAppleIap2Class, usb::kAppleIap2SubClass, usb::kAppleIap2Protocol);
    iap.endpoints.push_back(makeEndpoint(kIapIn, usb::kEpTypeBulk, 512U));
    iap.endpoints.push_back(makeEndpoint(kIapOut, usb::kEpTypeBulk, 512U));
    usb::InterfaceDescriptor ctl =
        makeInterface(1U, 0U, usb::kClassCommunications, usb::kSubClassCdcNcm, 0U);
    ctl.endpoints.push_back(makeEndpoint(kNcmNotify, usb::kEpTypeInterrupt, 16U));
    ctl.cdc_union.present = true;
    ctl.cdc_union.control_interface = 1U;
    ctl.cdc_union.subordinate_interfaces.push_back(2U);
    const usb::InterfaceDescriptor idle =
        makeInterface(2U, 0U, usb::kClassCdcData, 0U, usb::kProtocolCdcNcmData);
    usb::InterfaceDescriptor data =
        makeInterface(2U, 1U, usb::kClassCdcData, 0U, usb::kProtocolCdcNcmData);
    data.endpoints.push_back(makeEndpoint(kNcmIn, usb::kEpTypeBulk, 512U));
    data.endpoints.push_back(makeEndpoint(kNcmOut, usb::kEpTypeBulk, 512U));
    c.interfaces.push_back(iap);
    c.interfaces.push_back(ctl);
    c.interfaces.push_back(idle);
    c.interfaces.push_back(data);
    return c;
}

void closeFd(int& fd) {
#ifdef __linux__
    if (fd >= 0) {
        ::close(fd);
    }
#endif
    fd = -1;
}

}  // namespace

// ------------------------------------------------------------------------------------------------
// Helper process
// ------------------------------------------------------------------------------------------------

#ifdef __linux__

bool ProcessRoleSwapLauncher::launch(int fds_out[3]) {
    if (busy()) {
        return false;
    }
    int mine[3] = {-1, -1, -1};
    int theirs[3] = {-1, -1, -1};
    bool ok = true;
    for (int i = 0; i < 3 && ok; ++i) {
        int sv[2];
        ok = ::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) == 0;
        if (ok) {
            mine[i] = sv[0];
            // Away from 0..5, so the dup2() below cannot overwrite one that is still needed.
            theirs[i] = ::fcntl(sv[1], F_DUPFD_CLOEXEC, 10);
            ::close(sv[1]);
            ok = theirs[i] >= 0 && ::fcntl(mine[i], F_SETFL, O_NONBLOCK) == 0;
        }
    }
    const std::string dir = data_dir_;
    char* const argv[] = {const_cast<char*>("rswap-helper"),
                          const_cast<char*>(role_swap::kHelperFlag),
                          const_cast<char*>("3"),
                          const_cast<char*>("4"),
                          const_cast<char*>("5"),
                          const_cast<char*>(dir.c_str()),
                          NULL};
    const pid_t pid = ok ? ::fork() : -1;
    if (pid == 0) {
        // Only async-signal-safe calls: carplayd has threads.
        for (int i = 0; i < 3; ++i) {
            if (::dup2(theirs[i], 3 + i) < 0) {
                ::_exit(127);
            }
        }
        for (int fd = 6; fd < 1024; ++fd) {
            ::close(fd);
        }
        ::execv("/proc/self/exe", argv);
        ::_exit(127);
    }
    const int err = errno;
    for (int i = 0; i < 3; ++i) {
        closeFd(theirs[i]);
        if (pid > 0) {
            fds_out[i] = mine[i];
        } else {
            closeFd(mine[i]);
        }
    }
    if (pid < 0) {
        CARPLAY_LOG_ERROR(kTag, "cannot start the helper: %s", strerror(err));
        return false;
    }
    pid_ = static_cast<int>(pid);
    return true;
}

bool ProcessRoleSwapLauncher::busy() {
    if (pid_ > 0) {
        const pid_t r = ::waitpid(static_cast<pid_t>(pid_), NULL, WNOHANG);
        if (r == 0) {
            return true;
        }
        pid_ = -1;
    }
    // A helper of an earlier carplayd may still be restoring host mode.
    const int fd = ::open(role_swap::kLockFile, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    const bool held = ::flock(fd, LOCK_EX | LOCK_NB) != 0;
    ::close(fd);
    return held;
}

#else

bool ProcessRoleSwapLauncher::launch(int[3]) { return false; }
bool ProcessRoleSwapLauncher::busy() { return false; }

#endif

bool ProcessRoleSwapLauncher::supported() { return pathExists(udc_node_); }

// ------------------------------------------------------------------------------------------------
// RoleSwapUsbHost
// ------------------------------------------------------------------------------------------------

RoleSwapUsbHost::RoleSwapUsbHost(UsbHostInterface& real, RoleSwapLauncher& launcher)
    : real_(&real),
      launcher_(&launcher),
      reactor_(NULL),
      listener_(NULL),
      mode_(kHost),
      timer_(Reactor::kNoTimer),
      next_id_(1U),
      session_(0U),
      failed_swaps_(0U),
      gave_up_logged_(false),
      unsupported_logged_(false),
      dongle_ntb_max_(static_cast<uint32_t>(role_swap::kMaxTransfer)),
      traced_(0U) {
    control_.owner = this;
    control_.fd = -1;
    iap_.owner = this;
    iap_.fd = -1;
    iap_.in_ep = kIapIn;
    iap_.out_ep = kIapOut;
    ncm_.owner = this;
    ncm_.fd = -1;
    ncm_.in_ep = kNcmIn;
    ncm_.out_ep = kNcmOut;
    info_.vendor_id = usb::kAppleVendorId;
    info_.product_id = 0x12a8U;
    info_.configuration_value = 1U;
    info_.sysfs_name = "role-swap";
    desc_.id_vendor = info_.vendor_id;
    desc_.id_product = info_.product_id;
    desc_.num_configurations = 1U;
    configs_.push_back(makeConfiguration());
}

RoleSwapUsbHost::~RoleSwapUsbHost() { stop(); }

bool RoleSwapUsbHost::start(Reactor& reactor, UsbHostListener* listener) {
    if (reactor_ != NULL || !reactor.initialized()) {
        return false;
    }
    reactor_ = &reactor;
    listener_ = listener;
    if (launcher_->busy()) {
        mode_ = kRestoring;
        scheduleTimer(250);
        return true;
    }
    mode_ = kHost;
    if (!real_->start(reactor, listener)) {
        reactor_ = NULL;
        listener_ = NULL;
        return false;
    }
    return true;
}

void RoleSwapUsbHost::stop() {
    cancelTimer();
    ++session_;
    real_->stop();
    closeSockets();
    mode_ = kHost;  // start() asks the launcher whether the helper is still restoring
    reactor_ = NULL;
    listener_ = NULL;
}

void RoleSwapUsbHost::scheduleTimer(int64_t delay_ms) {
    cancelTimer();
    if (reactor_ != NULL) {
        timer_ = reactor_->startTimer(delay_ms, 0, this);
    }
}

void RoleSwapUsbHost::cancelTimer() {
    if (timer_ != Reactor::kNoTimer && reactor_ != NULL) {
        reactor_->cancelTimer(timer_);
    }
    timer_ = Reactor::kNoTimer;
}

bool RoleSwapUsbHost::requestCarPlayModeSwitch(const AppleCarPlaySwitchRequest& req) {
    if (mode_ != kHost) {
        return false;
    }
    if (real_->requestCarPlayModeSwitch(req)) {
        return true;  // an iPhone: the head unit stays the USB host
    }
#ifdef __linux__
    // One failed request is no proof of a dongle: an iPhone that was only busy accepts the next.
    if (real_->isDeviceOpen()) {
        ::usleep(kRetryDelayUs);
        if (real_->requestCarPlayModeSwitch(req)) {
            CARPLAY_LOG_INFO(kTag, "device accepted 0xC0/0x52 at the second request: no dongle");
            return true;
        }
    }
#endif
    if (!real_->isDeviceOpen()) {
        return false;
    }
    std::vector<uint8_t> cap(4U, 0U);
    int actual = 0;
    if (!real_->controlTransfer(kUsbVendorDeviceIn, kReqGetRoleSwap, 0U, 0U, cap, 1000U, &actual) ||
        actual < 1 || cap.empty() || (cap[0] & 1U) == 0U) {
        CARPLAY_LOG_INFO(kTag, "device offers no USB role swap");
        return false;
    }
    // Asked of the kernel each time instead of counted: the answer is the same for the whole boot,
    // so a restarted carplayd does not start disconnecting the dongle again.
    if (!launcher_->supported()) {
        if (!unsupported_logged_) {
            unsupported_logged_ = true;
            CARPLAY_LOG_WARN(kTag, "%s is missing: this firmware's USB port is host only, so "
                                   "wireless dongles that need a USB role swap cannot work",
                             role_swap::kUdcNode);
        }
        return false;
    }
    if (failed_swaps_ >= kMaxFailedSwaps) {
        if (!gave_up_logged_) {
            gave_up_logged_ = true;
            CARPLAY_LOG_WARN(kTag, "%u role swaps in a row brought no network traffic; giving up "
                                   "until carplayd restarts", failed_swaps_);
        }
        return false;
    }
    CARPLAY_LOG_INFO(kTag, "device rejects 0xC0/0x52 but offers a USB role swap: switching the "
                           "head unit to USB device mode (attempt %u)", failed_swaps_ + 1U);
    mode_ = kPending;
    // Now, not in launchHelper(): the next hotplug poll would open the dongle again, and the bridge
    // would take it for a device that came back without CarPlay interfaces and cancel the swap.
    // No open handle and no polling either while the host controller goes away.
    real_->stop();
    scheduleTimer(0);  // runs after the caller has dropped its device state
    return true;
}

void RoleSwapUsbHost::onTimer(uint32_t timer_id) {
    if (timer_id != timer_) {
        return;
    }
    timer_ = Reactor::kNoTimer;
    if (mode_ == kPending) {
        launchHelper();
    } else if (mode_ == kRestoring) {
        if (launcher_->busy()) {
            scheduleTimer(250);
            return;
        }
        CARPLAY_LOG_INFO(kTag, "USB controller is back in host mode");
        mode_ = kHost;
        if (!real_->start(*reactor_, listener_)) {
            CARPLAY_LOG_ERROR(kTag, "USB host restart failed");
        }
    } else if (mode_ == kGadget) {
        const uint64_t my_session = session_;
        deliverIn(iap_);
        if (session_ == my_session) {
            deliverIn(ncm_);
        }
    }
}

void RoleSwapUsbHost::launchHelper() {
    ++failed_swaps_;
    int fds[3] = {-1, -1, -1};
    if (!launcher_->launch(fds)) {
        mode_ = kRestoring;
        scheduleTimer(1000);
        if (listener_ != NULL) {
            listener_->onUsbDeviceRemoved();  // as in endSession()
        }
        return;
    }
    control_.fd = fds[0];
    iap_.fd = fds[1];
    ncm_.fd = fds[2];
    mode_ = kStarting;
    if (!reactor_->add(control_.fd, &control_, kPollIn) || !reactor_->add(iap_.fd, &iap_, kPollIn) ||
        !reactor_->add(ncm_.fd, &ncm_, kPollIn)) {
        endSession("no free reactor slot", true);
    }
}

/// The first chunks of a session in hex: dongles differ in how they speak iAP2.
void RoleSwapUsbHost::traceIap2(const char* dir, const uint8_t* data, size_t len) {
    static const unsigned kMaxTraced = 80U;
    // Link header and message id only: the payload can hold names and serial numbers.
    static const size_t kMaxBytes = 15U;
    if (traced_ >= kMaxTraced) {
        return;
    }
    ++traced_;
    static const char kHex[] = "0123456789abcdef";
    std::string hex;
    for (size_t i = 0; i < len && i < kMaxBytes; ++i) {
        hex += kHex[data[i] >> 4];
        hex += kHex[data[i] & 0x0fU];
    }
    CARPLAY_LOG_INFO(kTag, "iAP2 %s %u bytes: %s%s", dir, static_cast<unsigned>(len), hex.c_str(),
                     len > kMaxBytes ? "..." : "");
}

void RoleSwapUsbHost::closeSockets() {
    int* fds[3] = {&control_.fd, &iap_.fd, &ncm_.fd};
    for (int i = 0; i < 3; ++i) {
        if (*fds[i] >= 0 && reactor_ != NULL) {
            reactor_->remove(*fds[i]);
        }
        closeFd(*fds[i]);
    }
    Channel* channels[2] = {&iap_, &ncm_};
    for (int i = 0; i < 2; ++i) {
        channels[i]->in_waiting.clear();
        channels[i]->in_data.clear();
        channels[i]->out_waiting.clear();
        channels[i]->out_queue.clear();
    }
}

void RoleSwapUsbHost::endSession(const char* why, bool notify) {
    if (mode_ != kStarting && mode_ != kGadget) {
        return;
    }
    CARPLAY_LOG_INFO(kTag, "leaving USB device mode: %s", why);
    ++session_;
    closeSockets();  // the helper sees end of file and restores host mode
    mode_ = kRestoring;
    scheduleTimer(250);
    // Also without an announced device: the bridge still waits for the accepted swap and would
    // not ask the dongle again when it is back on the host bus.
    if (notify && listener_ != NULL) {
        listener_->onUsbDeviceRemoved();
    }
}

void RoleSwapUsbHost::announceDevice(uint32_t dongle_ntb_max) {
    if (mode_ != kStarting) {
        return;
    }
    dongle_ntb_max_ = dongle_ntb_max;
    traced_ = 0U;
    mode_ = kGadget;
    CARPLAY_LOG_INFO(kTag, "dongle configured the head unit's iAP2 + CDC-NCM interfaces");
    if (listener_ != NULL) {
        // Copies: the callback may end the session.
        const UsbDeviceInfo info = info_;
        const usb::DeviceDescriptor desc = desc_;
        const std::vector<usb::ConfigurationDescriptor> configs = configs_;
        listener_->onUsbDeviceArrived(info, desc, configs);
    }
}

void RoleSwapUsbHost::onControlReadable() {
#ifdef __linux__
    const uint64_t my_session = session_;
    for (int i = 0; i < 32 && session_ == my_session && control_.fd >= 0; ++i) {
        uint8_t b[512];
        const ssize_t n = ::recv(control_.fd, b, sizeof(b), MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            return;
        }
        if (n <= 0) {
            endSession("helper ended", true);
            return;
        }
        const std::string text(b + 1, b + n);
        if (b[0] == role_swap::kMsgLog) {
            CARPLAY_LOG_INFO(kTag, "helper: %s", text.c_str());
        } else if (b[0] == role_swap::kMsgLost) {
            endSession(text.c_str(), true);
        } else if (b[0] == role_swap::kMsgReady && n >= 5) {
            announceDevice(static_cast<uint32_t>(b[1]) | (static_cast<uint32_t>(b[2]) << 8) |
                           (static_cast<uint32_t>(b[3]) << 16) |
                           (static_cast<uint32_t>(b[4]) << 24));
        }
    }
#endif
}

void RoleSwapUsbHost::onChannelReadable(Channel& c) {
#ifdef __linux__
    const uint64_t my_session = session_;
    uint8_t b[role_swap::kMaxTransfer + 1U];
    for (int i = 0; i < 16 && session_ == my_session && c.fd >= 0; ++i) {
        const ssize_t n = ::recv(c.fd, b, sizeof(b), MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            return;
        }
        if (n <= 0) {
            endSession("helper closed a data channel", true);
            return;
        }
        if (b[0] == role_swap::kDataIn) {
            if (&c == &ncm_) {
                failed_swaps_ = 0U;  // the network side works
            } else {
                traceIap2("from dongle", b + 1, static_cast<size_t>(n) - 1U);
            }
            if (c.in_data.size() >= kMaxBufferedIn) {
                endSession("data arrives but nobody reads it", true);
                return;
            }
            c.in_data.push_back(std::vector<uint8_t>(b + 1, b + n));
            deliverIn(c);
        } else if (!c.out_waiting.empty()) {
            const Urb u = c.out_waiting.front();
            c.out_waiting.pop_front();
            if (listener_ != NULL) {
                listener_->onUsbUrbComplete(u.id, u.endpoint, false,
                                            b[0] == role_swap::kDataSent ? 0 : -EPROTO, NULL, 0U,
                                            u.ctx);
            }
        }
    }
#else
    (void)c;
#endif
}

void RoleSwapUsbHost::deliverIn(Channel& c) {
    const uint64_t my_session = session_;
    while (session_ == my_session && mode_ == kGadget && listener_ != NULL &&
           !c.in_data.empty() && !c.in_waiting.empty()) {
        const Urb u = c.in_waiting.front();
        c.in_waiting.pop_front();
        std::vector<uint8_t> data;
        data.swap(c.in_data.front());
        c.in_data.pop_front();
        listener_->onUsbUrbComplete(u.id, u.endpoint, true, 0, data.empty() ? NULL : &data[0],
                                    data.size(), u.ctx);
    }
}

void RoleSwapUsbHost::flushChannel(Channel& c) {
#ifdef __linux__
    while (c.fd >= 0 && !c.out_queue.empty()) {
        const std::vector<uint8_t>& m = c.out_queue.front();
        const ssize_t n = ::send(c.fd, &m[0], m.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n < 0) {
            break;  // full: onWritable() continues; closed: the readable event ends the session
        }
        c.out_queue.pop_front();
    }
    if (c.fd >= 0 && reactor_ != NULL) {
        reactor_->modify(c.fd, c.out_queue.empty() ? kPollIn : (kPollIn | kPollOut));
    }
#else
    (void)c;
#endif
}

RoleSwapUsbHost::Channel* RoleSwapUsbHost::channelFor(uint8_t endpoint) {
    if (endpoint == iap_.in_ep || endpoint == iap_.out_ep) {
        return &iap_;
    }
    if (endpoint == ncm_.in_ep || endpoint == ncm_.out_ep) {
        return &ncm_;
    }
    return NULL;
}

uint64_t RoleSwapUsbHost::submitBulkIn(uint8_t endpoint, size_t max_bytes, void* user_ctx) {
    if (mode_ == kHost) {
        return real_->submitBulkIn(endpoint, max_bytes, user_ctx);
    }
    if (mode_ != kGadget) {
        return 0U;
    }
    Channel* c = channelFor(endpoint);
    if (c == NULL) {
        return endpoint == kNcmNotify ? next_id_++ : 0U;  // we send notifications, never get any
    }
    Urb u;
    u.id = next_id_++;
    u.endpoint = endpoint;
    u.ctx = user_ctx;
    c->in_waiting.push_back(u);
    if (!c->in_data.empty()) {
        // Never complete inside submit: come back through the reactor.
        scheduleTimer(0);
    }
    return u.id;
}

uint64_t RoleSwapUsbHost::submitBulkOut(uint8_t endpoint, const uint8_t* data, size_t len,
                                        bool zero_packet, void* user_ctx) {
    if (mode_ == kHost) {
        return real_->submitBulkOut(endpoint, data, len, zero_packet, user_ctx);
    }
    Channel* c = mode_ == kGadget ? channelFor(endpoint) : NULL;
    if (c == NULL || c->fd < 0 || data == NULL || len == 0U || len > role_swap::kMaxTransfer) {
        return 0U;
    }
    Urb u;
    u.id = next_id_++;
    u.endpoint = endpoint;
    u.ctx = user_ctx;
    if (c == &iap_) {
        traceIap2("to dongle", data, len);
    }
    c->out_waiting.push_back(u);
    c->out_queue.push_back(std::vector<uint8_t>(data, data + len));
    flushChannel(*c);
    return u.id;
}

bool RoleSwapUsbHost::discardUrb(uint64_t urb_id) {
    // The helper is already writing it to the dongle; it completes or the session ends.
    return mode_ == kHost && real_->discardUrb(urb_id);
}

void RoleSwapUsbHost::closeCurrentDevice() {
    if (mode_ == kHost || mode_ == kPending) {
        real_->closeCurrentDevice();
    } else {
        endSession("closed by carplayd", false);
    }
}

void RoleSwapUsbHost::ignoreCurrentDevice() {
    if (mode_ == kHost) {
        real_->ignoreCurrentDevice();
    } else {
        closeCurrentDevice();
    }
}

bool RoleSwapUsbHost::isDeviceOpen() const {
    return mode_ == kGadget || ((mode_ == kHost || mode_ == kPending) && real_->isDeviceOpen());
}

const UsbDeviceInfo& RoleSwapUsbHost::currentDevice() const {
    return mode_ == kGadget ? info_ : real_->currentDevice();
}

const usb::DeviceDescriptor& RoleSwapUsbHost::deviceDescriptor() const {
    return mode_ == kGadget ? desc_ : real_->deviceDescriptor();
}

const std::vector<usb::ConfigurationDescriptor>& RoleSwapUsbHost::configurations() const {
    return mode_ == kGadget ? configs_ : real_->configurations();
}

bool RoleSwapUsbHost::setConfiguration(uint8_t config_value) {
    return mode_ == kGadget || (mode_ == kHost && real_->setConfiguration(config_value));
}

bool RoleSwapUsbHost::switchConfiguration(uint8_t target, uint8_t hint_active, bool detach_kernel,
                                          bool detach_usbfs, UsbClaimStatus& status_out,
                                          std::string& driver_out) {
    if (mode_ == kHost) {
        return real_->switchConfiguration(target, hint_active, detach_kernel, detach_usbfs,
                                          status_out, driver_out);
    }
    status_out = mode_ == kGadget ? kUsbClaimOk : kUsbClaimError;
    driver_out.clear();
    return mode_ == kGadget;
}

bool RoleSwapUsbHost::lastSwitchLeftBus() const {
    return mode_ == kHost && real_->lastSwitchLeftBus();
}

bool RoleSwapUsbHost::claimInterface(uint8_t interface_number, bool detach_kernel_driver) {
    return mode_ == kGadget ||
           (mode_ == kHost && real_->claimInterface(interface_number, detach_kernel_driver));
}

bool RoleSwapUsbHost::claimInterfaceWithStatus(uint8_t interface_number, bool detach_kernel,
                                               bool detach_usbfs, UsbClaimStatus& status_out,
                                               std::string& driver_out) {
    if (mode_ == kHost) {
        return real_->claimInterfaceWithStatus(interface_number, detach_kernel, detach_usbfs,
                                               status_out, driver_out);
    }
    status_out = mode_ == kGadget ? kUsbClaimOk : kUsbClaimError;
    driver_out.clear();
    return mode_ == kGadget;
}

bool RoleSwapUsbHost::releaseInterface(uint8_t interface_number) {
    return mode_ == kGadget || (mode_ == kHost && real_->releaseInterface(interface_number));
}

bool RoleSwapUsbHost::setInterface(uint8_t interface_number, uint8_t alt_setting) {
    return mode_ == kGadget || (mode_ == kHost && real_->setInterface(interface_number, alt_setting));
}

bool RoleSwapUsbHost::resetDevice() { return mode_ == kHost && real_->resetDevice(); }

bool RoleSwapUsbHost::controlTransfer(uint8_t request_type, uint8_t request, uint16_t value,
                                      uint16_t index, std::vector<uint8_t>& data_io,
                                      uint32_t timeout_ms, int* actual_len_out) {
    if (mode_ == kHost) {
        return real_->controlTransfer(request_type, request, value, index, data_io, timeout_ms,
                                      actual_len_out);
    }
    if (mode_ != kGadget) {
        return false;
    }
    if (request_type == ncm::kReqTypeClassIn && request == ncm::kReqGetNtbParameters) {
        // As the bridge reads it: "in" is dongle -> head unit, "out" is limited by the dongle.
        ncm::NtbParameters p;
        p.ntb_in_max_size = static_cast<uint32_t>(role_swap::kMaxTransfer);
        p.ntb_out_max_size = dongle_ntb_max_;
        p.ntb_out_max_datagrams = 0U;
        ncm::encodeNtbParameters(p, data_io);
        if (actual_len_out != NULL) {
            *actual_len_out = static_cast<int>(data_io.size());
        }
        return true;
    }
    if (actual_len_out != NULL) {
        *actual_len_out = 0;
    }
    return request_type == ncm::kReqTypeClassOut;  // the remaining requests only configure a device
}

bool RoleSwapUsbHost::readStringDescriptor(uint8_t string_index, std::string& out) {
    return mode_ == kHost && real_->readStringDescriptor(string_index, out);
}

bool RoleSwapUsbHost::queryActiveConfiguration(uint8_t& config_value_out) {
    if (mode_ == kGadget) {
        config_value_out = 1U;
        return true;
    }
    return mode_ == kHost && real_->queryActiveConfiguration(config_value_out);
}

bool RoleSwapUsbHost::queryAppleUsbMode(std::vector<uint8_t>& mode_out) {
    return mode_ == kHost && real_->queryAppleUsbMode(mode_out);
}

}  // namespace platform
}  // namespace carplay
