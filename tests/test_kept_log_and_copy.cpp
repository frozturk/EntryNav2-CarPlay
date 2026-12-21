// Unit tests for bounded persistent daemon log rotation and USB stick log export.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "carplay/platform/evo_process.hpp"
#include "carplay/platform/file_util.hpp"
#include "carplay/platform/kept_log.hpp"
#include "carplay/platform/log_copy.hpp"
#include "test_support.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <string>
#include <vector>

namespace plat = carplay::platform;

namespace {

std::string makeTempDir(const char* prefix) {
#ifndef _WIN32
    char tmpl[128];
    snprintf(tmpl, sizeof(tmpl), "/tmp/%s_XXXXXX", prefix);
    char* d = mkdtemp(tmpl);
    return d ? std::string(d) : std::string("/tmp/carplay_log_test_fallback");
#else
    (void)prefix;
    return "build/log_copy_tmp";
#endif
}

void removeTempDir(const std::string& dir) {
#ifndef _WIN32
    if (dir.empty()) return;
    std::vector<std::string> args;
    args.push_back("-rf");
    args.push_back(dir);
    std::string out;
    plat::runCommand("rm", args, out, 5000);
#else
    (void)dir;
#endif
}

}  // namespace

#ifndef _WIN32
TEST_CASE(keptLogOpenAndRotationCap) {
    const std::string dir = makeTempDir("kept_log");
    const std::string keep_marker = dir + "/keep_logs";
    const std::string maint_marker = dir + "/maintenance";
    const std::string kept = dir + "/carplayd.log";
    const std::string kept_old = dir + "/carplayd.old.log";
    const std::string ram = dir + "/service.log";

    // Without keep_logs marker: writes to RAM file directly.
    const char* chosen = NULL;
    int fd = plat::openServiceLogFd(keep_marker.c_str(), maint_marker.c_str(),
                                    kept.c_str(), kept_old.c_str(), ram.c_str(), &chosen, 64);
    REQUIRE(fd >= 0);
    CHECK_EQ(ram, std::string(chosen));
    CHECK_EQ(static_cast<int>(plat::kKeptLogNotKept),
             static_cast<int>(plat::rotateKeptLogIfNeeded(fd, kept.c_str(), kept_old.c_str(), 64)));
    close(fd);

    // Enable keep_logs marker: opens kept log and symlinks RAM path -> kept log.
    const uint8_t one[2] = {'1', '\n'};
    REQUIRE(plat::writeFileAtomic(keep_marker, one, sizeof(one)));
    fd = plat::openServiceLogFd(keep_marker.c_str(), maint_marker.c_str(),
                                kept.c_str(), kept_old.c_str(), ram.c_str(), &chosen, 64);
    REQUIRE(fd >= 0);
    CHECK_EQ(kept, std::string(chosen));
    struct stat lst;
    REQUIRE(lstat(ram.c_str(), &lst) == 0);
    CHECK(S_ISLNK(lst.st_mode));

    // Under limit -> WithinLimit.
    const char* small = "hello\n";
    REQUIRE(write(fd, small, strlen(small)) == static_cast<ssize_t>(strlen(small)));
    CHECK_EQ(static_cast<int>(plat::kKeptLogWithinLimit),
             static_cast<int>(plat::rotateKeptLogIfNeeded(fd, kept.c_str(), kept_old.c_str(), 64)));

    // Exceed limit -> copies to .old and truncates current fd to 0.
    std::string big(100U, 'A');
    REQUIRE(write(fd, big.data(), big.size()) == static_cast<ssize_t>(big.size()));
    CHECK_EQ(static_cast<int>(plat::kKeptLogRotated),
             static_cast<int>(plat::rotateKeptLogIfNeeded(fd, kept.c_str(), kept_old.c_str(), 64)));

    struct stat cur_st, old_st;
    REQUIRE(fstat(fd, &cur_st) == 0);
    REQUIRE(stat(kept_old.c_str(), &old_st) == 0);
    CHECK_EQ(static_cast<off_t>(0), cur_st.st_size);
    CHECK(old_st.st_size >= 100);
    close(fd);

    // Turning off keep_logs unlinks stale symlink and opens regular RAM file.
    REQUIRE(plat::removeFile(keep_marker));
    fd = plat::openServiceLogFd(keep_marker.c_str(), maint_marker.c_str(),
                                kept.c_str(), kept_old.c_str(), ram.c_str(), &chosen, 64);
    REQUIRE(fd >= 0);
    CHECK_EQ(ram, std::string(chosen));
    REQUIRE(lstat(ram.c_str(), &lst) == 0);
    CHECK(S_ISREG(lst.st_mode));
    close(fd);

    removeTempDir(dir);
}
#endif

#ifndef _WIN32
static std::string readAll(const std::string& path) {
    std::string out;
    FILE* f = fopen(path.c_str(), "rb");
    if (f == NULL) return out;
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1U, sizeof(buf), f)) > 0U) out.append(buf, n);
    fclose(f);
    return out;
}

TEST_CASE(ramLogIsBoundedAndNeverFollowsSymlinks) {
    const std::string dir = makeTempDir("ram_log");
    const std::string ram = dir + "/service.log";
    const std::string ram_old = dir + "/service.old.log";
    const std::string victim = dir + "/victim.txt";
    const uint8_t keep[4] = {'k', 'e', 'e', 'p'};
    REQUIRE(plat::writeFileAtomic(victim, keep, sizeof(keep)));
    // A planted symlink where the rotation writes its temp file must not be written through.
    REQUIRE(symlink(victim.c_str(), (ram_old + ".tmp").c_str()) == 0);

    const char* chosen = NULL;
    const int fd = plat::openServiceLogFd((dir + "/no_keep").c_str(), (dir + "/no_maint").c_str(),
                                          (dir + "/k.log").c_str(), (dir + "/k.old.log").c_str(),
                                          ram.c_str(), &chosen, 64);
    REQUIRE(fd >= 0);
    CHECK_EQ(ram, std::string(chosen));
    const std::string first(100U, 'A');
    REQUIRE(write(fd, first.data(), first.size()) == static_cast<ssize_t>(first.size()));
    CHECK_EQ(static_cast<int>(plat::kKeptLogRotated),
             static_cast<int>(plat::rotateKeptLogIfNeeded(fd, ram.c_str(), ram_old.c_str(), 64)));
    CHECK_EQ(first, readAll(ram_old));
    CHECK_EQ(std::string("keep"), readAll(victim));
    CHECK_EQ(std::string(""), readAll(ram));
    // The log keeps working after the truncate and the newest content ends up in the next .old.
    const std::string second(90U, 'B');
    REQUIRE(write(fd, second.data(), second.size()) == static_cast<ssize_t>(second.size()));
    CHECK_EQ(second, readAll(ram));
    CHECK_EQ(static_cast<int>(plat::kKeptLogRotated),
             static_cast<int>(plat::rotateKeptLogIfNeeded(fd, ram.c_str(), ram_old.c_str(), 64)));
    CHECK_EQ(second, readAll(ram_old));

    // Another regular file at the given path (also what a swapped-in symlink target looks like): fd is not that
    // file any more, nothing is copied from it and nothing is rotated.
    const std::string other = dir + "/other.log";
    const std::string other_old = dir + "/other.old.log";
    REQUIRE(plat::writeFileAtomic(other, reinterpret_cast<const uint8_t*>(first.data()), first.size()));
    CHECK_EQ(static_cast<int>(plat::kKeptLogNotKept),
             static_cast<int>(plat::rotateKeptLogIfNeeded(fd, other.c_str(), other_old.c_str(), 64)));
    CHECK(!plat::pathExists(other_old));
    close(fd);

    // stderr-like descriptors that are not the log: a pipe and an unrelated regular file.
    int pfd[2];
    REQUIRE(pipe(pfd) == 0);
    CHECK_EQ(static_cast<int>(plat::kKeptLogNotKept),
             static_cast<int>(plat::rotateKeptLogIfNeeded(pfd[1], ram.c_str(), ram_old.c_str(), 64)));
    close(pfd[0]);
    close(pfd[1]);
    const int ofd = open(other.c_str(), O_WRONLY | O_APPEND);
    REQUIRE(ofd >= 0);
    CHECK_EQ(static_cast<int>(plat::kKeptLogNotKept),
             static_cast<int>(plat::rotateKeptLogIfNeeded(ofd, ram.c_str(), ram_old.c_str(), 64)));
    close(ofd);
    removeTempDir(dir);
}

TEST_CASE(writeFileAtomicNoSyncKeepsModeAndSymlinkSafety) {
    const std::string dir = makeTempDir("atomic_nosync");
    const std::string path = dir + "/last_run.txt";
    const std::string victim = dir + "/victim.txt";
    const uint8_t keep[4] = {'k', 'e', 'e', 'p'};
    REQUIRE(plat::writeFileAtomic(victim, keep, sizeof(keep)));
    REQUIRE(symlink(victim.c_str(), (path + ".tmp").c_str()) == 0);  // planted temp name

    const uint8_t a[3] = {'o', 'n', 'e'};
    REQUIRE(plat::writeFileAtomicNoSync(path, a, sizeof(a)));
    CHECK_EQ(std::string("one"), readAll(path));
    CHECK_EQ(std::string("keep"), readAll(victim));
    unsigned mode = 0U;
    REQUIRE(plat::posixMode(path, mode));
    CHECK_EQ(0600U, mode);
    CHECK(!plat::pathExists(path + ".tmp"));

    // Replaces an existing file, and a symlink at the final name is replaced, not followed.
    const uint8_t b[4] = {'t', 'w', 'o', '2'};
    REQUIRE(plat::writeFileAtomicNoSync(path, b, sizeof(b)));
    CHECK_EQ(std::string("two2"), readAll(path));
    REQUIRE(plat::removeFile(path));
    REQUIRE(symlink(victim.c_str(), path.c_str()) == 0);
    REQUIRE(plat::writeFileAtomicNoSync(path, a, sizeof(a)));
    CHECK_EQ(std::string("keep"), readAll(victim));
    struct stat lst;
    REQUIRE(lstat(path.c_str(), &lst) == 0);
    CHECK(S_ISREG(lst.st_mode));
    CHECK(!plat::writeFileAtomicNoSync(dir + "/missing/x", a, sizeof(a)));
    removeTempDir(dir);
}
#endif

TEST_CASE(usbStickMountParsing) {
    const std::string mounts =
        "/dev/root / ext4 ro,relatime 0 0\n"
        "tmpfs /tmp tmpfs rw,nosuid 0 0\n"
        "/dev/sda1 /media/usb0 vfat ro,relatime 0 0\n"
        "/dev/sdb1 /media/usb\\040stick vfat rw,relatime,fmask=0022 0 0\n"
        "/dev/sdc1 /media/usb2 exfat rw,nosuid 0 0\n";

    const std::vector<plat::UsbMountEntry> entries = plat::parseUsbStickMounts(mounts);
    REQUIRE(entries.size() == 3U);
    CHECK_EQ(std::string("/media/usb0"), entries[0].mount_point);
    CHECK(!entries[0].writable);
    CHECK_EQ(std::string("/media/usb stick"), entries[1].mount_point);
    CHECK(entries[1].writable);
    CHECK_EQ(std::string("/media/usb2"), entries[2].mount_point);
    CHECK(entries[2].writable);

    CHECK_EQ(std::string("/media/usb stick"), plat::findWritableUsbStick(mounts));
    CHECK_EQ(std::string(""), plat::findWritableUsbStick("/dev/root / ext4 ro 0 0\n"));
}

TEST_CASE(copyLogsToStickDirCopiesFilesAndHandlesEmpty) {
    const std::string root = makeTempDir("log_copy");
    const std::string src_dir = root + "/src";
    const std::string stick = root + "/stick";
    REQUIRE(plat::ensurePrivateDirectory(src_dir));
    REQUIRE(plat::ensurePrivateDirectory(stick));

    std::vector<plat::LogCopySource> sources;
    sources.push_back(plat::LogCopySource(src_dir + "/app.log", "app.log", true));
    sources.push_back(plat::LogCopySource(src_dir + "/carplay.conf", "carplay.conf", false));

    // Only config file present, no actual log files -> kLogCopyNoLogs.
    const char* conf_txt = "wireless=1\n";
    REQUIRE(plat::writeFileAtomic(src_dir + "/carplay.conf",
                                  reinterpret_cast<const uint8_t*>(conf_txt), strlen(conf_txt)));
    std::string folder;
    CHECK_EQ(static_cast<int>(plat::kLogCopyNoLogs),
             static_cast<int>(plat::copyLogsToStickDir(stick, sources, "20261125-120000", folder)));

    // Add an actual log file -> kLogCopyOk and both files copied.
    const char* log_txt = "[10] CarPlay started\n";
    REQUIRE(plat::writeFileAtomic(src_dir + "/app.log",
                                  reinterpret_cast<const uint8_t*>(log_txt), strlen(log_txt)));
    CHECK_EQ(static_cast<int>(plat::kLogCopyOk),
             static_cast<int>(plat::copyLogsToStickDir(stick, sources, "20261125-120001", folder)));
    CHECK_EQ(stick + "/EntryCarPlay-logs/20261125-120001", folder);

    std::vector<uint8_t> copied;
    CHECK_EQ(static_cast<int>(plat::kFileReadOk),
             static_cast<int>(plat::readFileBounded(folder + "/app.log", 1024U, copied)));
    CHECK_EQ(std::string(log_txt),
             std::string(reinterpret_cast<const char*>(&copied[0]), copied.size()));

    removeTempDir(root);
}

int main() {
    return test_support::runAll("test_kept_log_and_copy");
}
