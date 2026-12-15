// Restart of the head unit after a USB update.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// /sbin/reboot can leave the screen black for about three minutes. The unit's Cortex-M4 can restart
// it in seconds: it accepts a UDS ECUReset (hardReset) over vMOST, the request a BMW tester sends.
// That method and the message values were found by Jiraiya43 (EntryNav2-Android-Auto); this is an
// independent implementation. Whatever the M4 answers, /sbin/reboot remains the fallback.

#ifndef CARPLAY_PLATFORM_HEAD_UNIT_RESTART_HPP
#define CARPLAY_PLATFORM_HEAD_UNIT_RESTART_HPP

#include <string>

#include "carplay/platform/vmost_client.hpp"

namespace carplay {
namespace platform {

enum HardResetReply {
    kHardResetNotSent = 0,
    kHardResetNoReply = 1,
    kHardResetPending = 2,
    kHardResetAccepted = 3,
    kHardResetRefused = 4  // UDS refusal or vMOST error
};

/// `kHardResetNoReply` when `msg` does not answer our request.
HardResetReply classifyHardResetReply(const VmostMsgView& msg);

/// Sends the request and waits `answer_ms` for the final answer (`pending_ms` more once the M4
/// reported "response pending"). The unit may go down at any moment after the send.
HardResetReply requestHardReset(VmostClient& vmost, int answer_ms, int pending_ms);

/// Seconds to let the M4 act before /sbin/reboot is used after all.
int restartFallbackDelaySec(HardResetReply reply);

/// Present in the data directory: always use /sbin/reboot.
static const char kFastRestartDisabledFile[] = "fast_restart.disabled";

/// Restarts the unit from a detached child process, so the caller can return its result first.
/// All data must have been written; the child calls sync() again before the request. Progress is
/// appended to `report_path`.
void restartHeadUnitDetached(const std::string& data_dir, const std::string& report_path);

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_HEAD_UNIT_RESTART_HPP
