// Unit tests for signed USB update verifier, atomic swap/recovery, and 2-press UpdateFlow.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "carplay/airplay_crypto.hpp"
#include "carplay/platform/evo_process.hpp"
#include "carplay/platform/file_util.hpp"
#include "carplay/platform/head_unit_restart.hpp"
#include "carplay/platform/update_flow.hpp"
#include "carplay/platform/usb_update.hpp"
#include "test_support.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <string>
#include <vector>

extern "C" {
#include "monocypher-ed25519.h"
}

namespace plat = carplay::platform;

namespace {

std::string makeTempDir(const char* prefix) {
#ifndef _WIN32
    char tmpl[128];
    snprintf(tmpl, sizeof(tmpl), "/tmp/%s_XXXXXX", prefix);
    char* d = mkdtemp(tmpl);
    return d ? std::string(d) : std::string("/tmp/usb_update_test_fallback");
#else
    (void)prefix;
    return "build/usb_update_tmp";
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

void appendUstarEntry(std::string& tar,
                      const std::string& name,
                      const std::string& data,
                      bool is_dir,
                      unsigned mode) {
    char hdr[512];
    memset(hdr, 0, sizeof(hdr));
    snprintf(hdr, 100, "%s", name.c_str());
    snprintf(hdr + 100, 8, "%07o", mode);
    snprintf(hdr + 108, 8, "%07o", 0U);
    snprintf(hdr + 116, 8, "%07o", 0U);
    snprintf(hdr + 124, 12, "%011o",
             static_cast<unsigned>(is_dir ? 0U : (data.size() & 0x3FFFFFFFU)));
    snprintf(hdr + 136, 12, "%011o", 0U);
    memset(hdr + 148, ' ', 8);
    hdr[156] = is_dir ? '5' : '0';
    memcpy(hdr + 257, "ustar", 6);
    memcpy(hdr + 263, "00", 2);
    unsigned sum = 0U;
    for (size_t i = 0; i < 512U; ++i) {
        sum += static_cast<unsigned char>(hdr[i]);
    }
    snprintf(hdr + 148, 7, "%06o", sum);
    hdr[155] = ' ';
    tar.append(hdr, 512U);
    if (!is_dir && !data.empty()) {
        tar.append(data);
        const size_t pad = (512U - (data.size() % 512U)) % 512U;
        tar.append(pad, '\0');
    }
}

std::string makeFakeArm32Elf(bool shared_lib, const char* interp) {
    // Minimal valid ARM32 little-endian EABI5 ELF with 1 PT_INTERP program header (for exec).
    std::string elf(256U, '\0');
    elf[0] = 0x7f;
    elf[1] = 'E';
    elf[2] = 'L';
    elf[3] = 'F';
    elf[4] = 1;  // ELFCLASS32
    elf[5] = 1;  // ELFDATA2LSB
    elf[6] = 1;  // EV_CURRENT
    // e_type (offset 16): ET_EXEC=2, ET_DYN=3
    elf[16] = shared_lib ? 3 : 2;
    // e_machine (offset 18): EM_ARM=40
    elf[18] = 40;
    // e_version (offset 20): 1
    elf[20] = 1;
    // e_phoff (offset 28): 52
    elf[28] = 52;
    // e_flags (offset 36): EF_ARM_EABI_VER5 = 0x05000000
    elf[39] = 0x05;
    // e_ehsize (offset 40): 52
    elf[40] = 52;
    // e_phentsize (offset 42): 32
    elf[42] = 32;
    // e_phnum (offset 44): always 1 program header (PT_INTERP for exec, PT_LOAD for .so).
    elf[44] = 1;

    if (!shared_lib && interp != NULL) {
        const size_t str_off = 128U;
        const size_t str_len = strlen(interp) + 1U;
        // PT_INTERP = 3 at offset 52
        elf[52] = 3;
        // p_offset = 128 at offset 56
        elf[56] = static_cast<char>(str_off);
        // p_filesz at offset 68
        elf[68] = static_cast<char>(str_len);
        memcpy(&elf[str_off], interp, str_len);
    } else {
        // PT_LOAD = 1 at offset 52, p_offset = 0, p_filesz = 64
        elf[52] = 1;
        elf[68] = 64;
    }
    return elf;
}

std::string buildSignedTestArchive(const std::string& version,
                                   const uint8_t secret_key[64],
                                   const std::string& bin_bytes,
                                   const std::string& so_bytes,
                                   const std::string& xml_bytes,
                                   bool tamper_sig = false) {
    const std::string root = "entrynav2-carplay-" + version;
    std::string manifest;
    manifest += "entrynav2-carplay update 1\n";
    manifest += "version " + version + "\n";

    char line[256];
    snprintf(line, sizeof(line), "file 0755 %lu %s opt/carplay/carplayd\n",
             static_cast<unsigned long>(bin_bytes.size()),
             plat::computeSha256Hex(bin_bytes.data(), bin_bytes.size()).c_str());
    manifest += line;
    snprintf(line, sizeof(line), "file 0755 %lu %s opt/hmi/data/ro/Plugins/EntryCarPlay/libEntryCarPlay.so\n",
             static_cast<unsigned long>(so_bytes.size()),
             plat::computeSha256Hex(so_bytes.data(), so_bytes.size()).c_str());
    manifest += line;
    snprintf(line, sizeof(line), "file 0644 %lu %s opt/hmi/data/ro/Plugins/EntryCarPlay/EntryCarPlay.xml\n",
             static_cast<unsigned long>(xml_bytes.size()),
             plat::computeSha256Hex(xml_bytes.data(), xml_bytes.size()).c_str());
    manifest += line;

    uint8_t sig[64];
    crypto_ed25519_sign(sig, secret_key,
                        reinterpret_cast<const uint8_t*>(manifest.data()), manifest.size());
    if (tamper_sig) {
        sig[0] ^= 0xFFU;
    }

    std::string tar;
    appendUstarEntry(tar, root + "/", "", true, 0755U);
    appendUstarEntry(tar, root + "/UPDATE", manifest, false, 0644U);
    appendUstarEntry(tar, root + "/UPDATE.sig",
                     std::string(reinterpret_cast<const char*>(sig), sizeof(sig)), false, 0644U);
    appendUstarEntry(tar, root + "/opt/carplay/carplayd", bin_bytes, false, 0755U);
    appendUstarEntry(tar, root + "/opt/hmi/data/ro/Plugins/EntryCarPlay/libEntryCarPlay.so",
                     so_bytes, false, 0644U);
    appendUstarEntry(tar, root + "/opt/hmi/data/ro/Plugins/EntryCarPlay/EntryCarPlay.xml",
                     xml_bytes, false, 0644U);
    tar.append(1024U, '\0');
    return tar;
}

}  // namespace

TEST_CASE(semVerValidationAndOrdering) {
    CHECK(plat::isValidSemVer("0.1.0-alpha.13"));
    CHECK(plat::isValidSemVer("1.2.3"));
    CHECK(!plat::isValidSemVer("v1.2.3"));
    CHECK(!plat::isValidSemVer("1.2"));
    CHECK(!plat::isValidSemVer("01.2.3"));

    CHECK(plat::compareSemVer("0.1.0-alpha.12", "0.1.0-alpha.13") < 0);
    CHECK(plat::compareSemVer("0.1.0-alpha.13", "0.1.0-alpha.13") == 0);
    CHECK(plat::compareSemVer("0.1.0-alpha.13", "0.1.0") < 0);
    CHECK(plat::compareSemVer("0.1.0", "0.2.0") < 0);
    CHECK(plat::compareSemVer("0.1.0-alpha.9", "0.1.0-alpha.10") < 0);
}

TEST_CASE(arm32ElfValidation) {
    std::string err;
    const std::string good_bin = makeFakeArm32Elf(false, plat::kEntryNav2Interpreter);
    CHECK(plat::checkArm32ElfForEntryNav2(good_bin, false, err));

    const std::string good_so = makeFakeArm32Elf(true, NULL);
    CHECK(plat::checkArm32ElfForEntryNav2(good_so, true, err));

    const std::string wrong_interp = makeFakeArm32Elf(false, "/lib/ld-linux.so.2");
    CHECK(!plat::checkArm32ElfForEntryNav2(wrong_interp, false, err));

    std::string wrong_arch = good_so;
    wrong_arch[18] = 62;  // EM_X86_64
    CHECK(!plat::checkArm32ElfForEntryNav2(wrong_arch, true, err));
}

TEST_CASE(verifySignedArchiveAndAtomicInstall) {
    uint8_t seed[32];
    for (size_t i = 0; i < 32U; ++i) seed[i] = static_cast<uint8_t>(i + 1U);
    uint8_t secret[64];
    uint8_t pub[32];
    crypto_ed25519_key_pair(secret, pub, seed);

    plat::Ed25519PublicKeyBytes pub_key;
    memcpy(pub_key.bytes, pub, 32U);
    std::vector<plat::Ed25519PublicKeyBytes> keys;
    keys.push_back(pub_key);

    const std::string bin = makeFakeArm32Elf(false, plat::kEntryNav2Interpreter);
    const std::string so = makeFakeArm32Elf(true, NULL);
    const std::string xml = "<plugin>EntryCarPlay</plugin>\n";

    const std::string good_tar = buildSignedTestArchive("0.1.0-alpha.14", secret, bin, so, xml, false);
    plat::VerifiedUpdatePackage pkg;
    std::string err;
    REQUIRE(plat::verifyUpdateArchive(good_tar, keys, pkg, err, true));
    CHECK_EQ(std::string("0.1.0-alpha.14"), pkg.manifest.version);
    CHECK_EQ(static_cast<size_t>(3U), pkg.manifest.files.size());

    // Tampered signature must fail.
    const std::string bad_tar = buildSignedTestArchive("0.1.0-alpha.14", secret, bin, so, xml, true);
    plat::VerifiedUpdatePackage bad_pkg;
    CHECK(!plat::verifyUpdateArchive(bad_tar, keys, bad_pkg, err, true));

    // Apply atomically to temp root and verify installed files + cleaned pending marker.
    const std::string root = makeTempDir("usb_install");
    const std::string pending = root + "/update-pending";
    std::string report;
    CHECK_EQ(static_cast<int>(plat::kUpdateInstalled),
             static_cast<int>(plat::applyVerifiedUpdateToRoot(pkg, root, pending, report)));
    CHECK(!plat::pathExists(pending));
    CHECK(plat::pathExists(root + "/opt/carplay/carplayd"));
    CHECK(plat::pathExists(root + "/opt/hmi/data/ro/Plugins/EntryCarPlay/EntryCarPlay.xml"));

    // Simulate power loss mid-swap: write `.new` + `update-pending`, then finishPendingUpdateInRoot.
    const std::string new_xml = "<plugin>Resumed</plugin>\n";
    REQUIRE(plat::writeFileAtomic(
        root + "/opt/hmi/data/ro/Plugins/EntryCarPlay/EntryCarPlay.xml.new",
        reinterpret_cast<const uint8_t*>(new_xml.data()), new_xml.size()));
    const std::string pending_line =
        "opt/hmi/data/ro/Plugins/EntryCarPlay/EntryCarPlay.xml\n";
    REQUIRE(plat::writeFileAtomic(
        pending, reinterpret_cast<const uint8_t*>(pending_line.data()), pending_line.size()));
    CHECK_EQ(static_cast<int>(plat::kUpdateInstalled),
             static_cast<int>(plat::finishPendingUpdateInRoot(root, pending, report)));
    CHECK(!plat::pathExists(pending));
    std::vector<uint8_t> read_xml;
    CHECK_EQ(static_cast<int>(plat::kFileReadOk),
             static_cast<int>(plat::readFileBounded(
                 root + "/opt/hmi/data/ro/Plugins/EntryCarPlay/EntryCarPlay.xml", 1024U, read_xml)));
    CHECK_EQ(new_xml, std::string(reinterpret_cast<const char*>(&read_xml[0]), read_xml.size()));

    removeTempDir(root);
}

TEST_CASE(updateFlowTwoPressAndSafetyGuards) {
    plat::UpdateFlow flow;
    CHECK_EQ(plat::rhmi::kTextUpdate, flow.textId());
    CHECK(!flow.blocksCarPlayStart());

    // Press 1 -> check.
    const plat::UpdateFlow::VehicleState running_ok(true, true);
    CHECK_EQ(static_cast<int>(plat::UpdateFlow::kActionStartCheck),
             static_cast<int>(flow.press(100L, running_ok)));
    CHECK_EQ(plat::rhmi::kTextUpdateChecking, flow.textId());

    // Helper finds newer update -> Ready.
    flow.helperExited(static_cast<int>(plat::kUpdateNewer), 102L);
    CHECK_EQ(plat::rhmi::kTextUpdateInstall, flow.textId());

    // Press 2 blocked while call or reverse gear active.
    const plat::UpdateFlow::VehicleState in_call(true, false);
    CHECK_EQ(static_cast<int>(plat::UpdateFlow::kActionNone),
             static_cast<int>(flow.press(105L, in_call)));
    CHECK_EQ(plat::rhmi::kTextUpdateNotNow, flow.textId());

    // Re-check -> Ready -> Press 2 stops CarPlay first.
    CHECK_EQ(static_cast<int>(plat::UpdateFlow::kActionStartCheck),
             static_cast<int>(flow.press(106L, running_ok)));
    flow.helperExited(static_cast<int>(plat::kUpdateNewer), 107L);
    CHECK_EQ(static_cast<int>(plat::UpdateFlow::kActionStopCarPlay),
             static_cast<int>(flow.press(108L, running_ok)));
    CHECK(flow.blocksCarPlayStart());
    CHECK_EQ(plat::rhmi::kTextUpdateStopping, flow.textId());

    // Once CarPlay exits, poll kicks off install.
    const plat::UpdateFlow::VehicleState stopped_ok(false, true);
    CHECK_EQ(static_cast<int>(plat::UpdateFlow::kActionStartInstall),
             static_cast<int>(flow.poll(110L, stopped_ok)));
    CHECK_EQ(plat::rhmi::kTextUpdateInstalling, flow.textId());

    // Install succeeds -> Restarting -> after 240 s switches to RestartByHand.
    flow.helperExited(static_cast<int>(plat::kUpdateInstalled), 115L);
    CHECK_EQ(plat::rhmi::kTextUpdateRestarting, flow.textId());
    CHECK(flow.blocksCarPlayStart());
    flow.poll(354L, stopped_ok);
    CHECK_EQ(plat::rhmi::kTextUpdateRestarting, flow.textId());
    flow.poll(355L, stopped_ok);
    CHECK_EQ(plat::rhmi::kTextUpdateRestartByHand, flow.textId());
}

TEST_CASE(releaseKeyIsBuiltInAndDataDirAddsAnother) {
    const std::string empty_dir = makeTempDir("usb_key_test");
    const std::vector<plat::Ed25519PublicKeyBytes> built_in = plat::loadTrustedUpdateKeys(empty_dir);
    REQUIRE(built_in.size() == 1U);
    CHECK_EQ(static_cast<uint8_t>(0x4cU), built_in[0].bytes[0]);
    CHECK_EQ(static_cast<uint8_t>(0x7cU), built_in[0].bytes[31]);

    const std::string key_hex =
        "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20\n";
    REQUIRE(plat::writeFileAtomic(
        empty_dir + "/update-pubkey.hex",
        reinterpret_cast<const uint8_t*>(key_hex.data()), key_hex.size()));
    const std::vector<plat::Ed25519PublicKeyBytes> loaded =
        plat::loadTrustedUpdateKeys(empty_dir);
    REQUIRE(loaded.size() == 2U);
    CHECK_EQ(static_cast<uint8_t>(0x01U), loaded[1].bytes[0]);
    CHECK_EQ(static_cast<uint8_t>(0x20U), loaded[1].bytes[31]);

    removeTempDir(empty_dir);
}

#ifndef _WIN32
namespace {

void putFile(const std::string& path, const std::string& data) {
    CHECK(plat::writeFileAtomic(path, reinterpret_cast<const uint8_t*>(data.data()), data.size()));
}

// vMOST message as libvmostclient hands it over.
struct RawMsg {
    uint16_t addr;
    uint8_t fblock;
    uint8_t inst;
    uint16_t fkt;
    uint32_t op;
    uint16_t len;
    const uint8_t* data;
};

struct FakeM4 {
    int fds[2];
    plat::VmostCallback cb;
    void* user;
    std::vector<std::string> answers;  // payloads after the request
    int send_result;
    int process_result;
    plat::VmostMsgOut sent;
    std::string sent_data;
    int sends;
    int disconnects;
} g_m4;

int m4Connect(plat::VmostCallback cb, void* user, int) {
    g_m4.cb = cb;
    g_m4.user = user;
    return 0;
}
int m4Register(uint8_t, uint8_t) { return 0; }
int m4Fd(int* fd) {
    *fd = g_m4.fds[0];
    return 0;
}
int m4Process() {
    char c;
    if (read(g_m4.fds[0], &c, 1) != 1 || g_m4.process_result != 0) return -1;
    const std::string a = g_m4.answers.front();
    g_m4.answers.erase(g_m4.answers.begin());
    RawMsg m;
    memset(&m, 0, sizeof(m));
    m.addr = 0x0100U;
    m.fblock = 0xFDU;
    m.inst = 0x41U;
    m.fkt = 0xC00U;
    m.op = plat::kMostOpStatus;
    m.len = static_cast<uint16_t>(a.size());
    m.data = reinterpret_cast<const uint8_t*>(a.data());
    g_m4.cb(&m, g_m4.user);
    return 0;
}
int m4Disconnect() {
    ++g_m4.disconnects;
    return 0;
}
int m4Send(void* msg) {
    g_m4.sent = *static_cast<plat::VmostMsgOut*>(msg);
    g_m4.sent_data.assign(reinterpret_cast<const char*>(g_m4.sent.data), g_m4.sent.len);
    ++g_m4.sends;
    for (size_t i = 0; i < g_m4.answers.size(); ++i) {
        if (write(g_m4.fds[1], "x", 1) != 1) return -1;
    }
    return g_m4.send_result;
}

plat::HardResetReply askM4(const std::vector<std::string>& answers, int send_result = 0,
                           int process_result = 0) {
    g_m4 = FakeM4();
    CHECK_EQ(0, socketpair(AF_UNIX, SOCK_STREAM, 0, g_m4.fds));
    g_m4.answers = answers;
    g_m4.send_result = send_result;
    g_m4.process_result = process_result;
    plat::VmostApi api;
    api.connect = &m4Connect;
    api.shadowRegister = &m4Register;
    api.shadowDeregister = &m4Register;
    api.fileDescriptorGet = &m4Fd;
    api.processMessages = &m4Process;
    api.disconnect = &m4Disconnect;
    api.send = &m4Send;
    plat::VmostClient vmost;
    vmost.setApiOverride(&api);
    const plat::HardResetReply r = plat::requestHardReset(vmost, 60, 60);
    close(g_m4.fds[0]);
    close(g_m4.fds[1]);
    return r;
}

}  // namespace

TEST_CASE(archiveNameIsFreeAndNewestValidOneWins) {
    uint8_t seed[32];
    memset(seed, 7, sizeof(seed));
    uint8_t secret[64];
    plat::Ed25519PublicKeyBytes key;
    crypto_ed25519_key_pair(secret, key.bytes, seed);
    const std::vector<plat::Ed25519PublicKeyBytes> keys(1U, key);
    const std::string bin = makeFakeArm32Elf(false, plat::kEntryNav2Interpreter);
    const std::string so = makeFakeArm32Elf(true, NULL);
    const std::string dir = makeTempDir("usb_names");
    plat::VerifiedUpdatePackage pkg;
    std::string err;

    CHECK_EQ(static_cast<int>(plat::kUpdateNoPackage),
             static_cast<int>(plat::selectUpdateArchive(dir, keys, pkg, err)));
    // Without our prefix it is not ours.
    putFile(dir + "/update.tar", buildSignedTestArchive("9.0.0", secret, bin, so, "x"));
    CHECK_EQ(static_cast<int>(plat::kUpdateNoPackage),
             static_cast<int>(plat::selectUpdateArchive(dir, keys, pkg, err)));

    // Damaged alone: refused, with the reason.
    putFile(dir + "/entrynav2-carplay-9.9.9.tar",
            buildSignedTestArchive("9.9.9", secret, bin, so, "x", true));
    CHECK_EQ(static_cast<int>(plat::kUpdateInvalid),
             static_cast<int>(plat::selectUpdateArchive(dir, keys, pkg, err)));
    CHECK(err.find("signature") != std::string::npos);

    // Browser-renamed copies are accepted; the signed version decides, not the name.
    putFile(dir + "/entrynav2-carplay-0.4.0-beta.9 (1).tar",
            buildSignedTestArchive("0.4.0-beta.10", secret, bin, so, "x"));
    putFile(dir + "/entrynav2-carplay-0.5.0.tar",
            buildSignedTestArchive("0.4.0-beta.9", secret, bin, so, "x"));
    CHECK_EQ(static_cast<int>(plat::kUpdateNewer),
             static_cast<int>(plat::selectUpdateArchive(dir, keys, pkg, err)));
    CHECK_EQ(std::string("0.4.0-beta.10"), pkg.manifest.version);
    CHECK(err.empty());
    removeTempDir(dir);
}

TEST_CASE(loaderCheckRefusesOnlyNewProblems) {
    const std::vector<std::string> p = plat::loaderProblems(
        "\tlibdl.so.2 => /lib/libdl.so.2 (0x76f0)\n"
        "\tlibnope.so.1 => not found\n"
        "undefined symbol: foo\t(/tmp/x/program)\n"
        "/tmp/x/program: /lib/libc.so.6: version `GLIBC_2.17' not found (required by /tmp/x/program)\n",
        "/tmp/x/program");
    REQUIRE(p.size() == 3U);
    CHECK_EQ(std::string("libnope.so.1 => not found"), p[0]);
    CHECK_EQ(std::string("undefined symbol: foo\t(<program>)"), p[1]);
    CHECK(p[2].find("/tmp/x") == std::string::npos);

    // The host's own loader, on this test program and on a copy that needs an unknown library.
    const char* const loaders[] = {"/lib64/ld-linux-x86-64.so.2", "/lib/ld-linux-aarch64.so.1",
                                   "/lib/ld-linux-armhf.so.3"};
    std::string loader;
    for (size_t i = 0; i < 3U && loader.empty(); ++i) {
        if (plat::pathExists(loaders[i])) loader = loaders[i];
    }
    std::vector<uint8_t> self;
    if (loader.empty() ||
        plat::readFileBounded("/proc/self/exe", 64U * 1024U * 1024U, self) != plat::kFileReadOk) {
        return;
    }
    const std::string good(self.begin(), self.end());
    std::string bad = good;
    const std::string lib("libstdc++.so.6\0", 15);
    const size_t at = bad.find(lib);
    REQUIRE(at != std::string::npos);
    bad.replace(at, lib.size() - 1U, "libnothere.so6");

    const std::string dir = makeTempDir("usb_loader");
    const std::string tmp = dir + "/tmp";
    REQUIRE(mkdir(tmp.c_str(), 0755) == 0);
    plat::VerifiedUpdatePackage pkg;
    plat::UpdateManifestFile mf;
    mf.rel_path = "carplayd";
    mf.mode = 0755U;
    mf.sha256_hex = "a";
    pkg.manifest.files.push_back(mf);
    pkg.contents.push_back(good);
    std::string err;
    const plat::UsbUpdateResult first = plat::checkPrograms(pkg, dir, loader, tmp, err);
    if (err.find("failed to map segment") != std::string::npos) {
        // qemu-user on a host with vm.mmap_min_addr above 0x8000 (ARM CI): the loader cannot map
        // any fixed-address program there. The installed copy then shows the same problem, so an
        // update is still not refused.
        putFile(dir + "/carplayd", good);
        err.clear();
        CHECK_EQ(static_cast<int>(plat::kUpdateNewer),
                 static_cast<int>(plat::checkPrograms(pkg, dir, loader, tmp, err)));
        removeTempDir(dir);
        return;
    }
    CHECK_EQ(static_cast<int>(plat::kUpdateNewer), static_cast<int>(first));
    CHECK_EQ(std::string(), err);

    pkg.contents[0] = bad;
    CHECK_EQ(static_cast<int>(plat::kUpdateIncompatible),
             static_cast<int>(plat::checkPrograms(pkg, dir, loader, tmp, err)));
    CHECK(err.find("libnothere.so6") != std::string::npos);
    putFile(dir + "/carplayd", good);
    CHECK_EQ(static_cast<int>(plat::kUpdateIncompatible),
             static_cast<int>(plat::checkPrograms(pkg, dir, loader, tmp, err)));

    // The installed copy has the same problem and evidently runs: not a reason to refuse.
    putFile(dir + "/carplayd", bad);
    CHECK_EQ(static_cast<int>(plat::kUpdateNewer),
             static_cast<int>(plat::checkPrograms(pkg, dir, loader, tmp, err)));
    pkg.contents[0] = "not a program";
    CHECK_EQ(static_cast<int>(plat::kUpdateIncompatible),
             static_cast<int>(plat::checkPrograms(pkg, dir, loader, tmp, err)));

    CHECK_EQ(0, rmdir(tmp.c_str()));  // nothing left behind
    CHECK(getenv("LD_TRACE_LOADED_OBJECTS") == NULL);
    CHECK_EQ(static_cast<int>(plat::kUpdateFailed),
             static_cast<int>(plat::checkPrograms(pkg, dir, loader, tmp, err)));
    removeTempDir(dir);
}

TEST_CASE(fastRestartRequestAndAnswers) {
    const std::string ok("\xF4\x63\x51\x01", 4);
    const std::string pending("\xF4\x63\x7F\x11\x78", 5);
    const std::string refused("\xF4\x63\x7F\x11\x22", 5);
    const std::string unrelated("\xF4\x63\x62\xF1\x90", 5);
    std::vector<std::string> a;

    CHECK_EQ(static_cast<int>(plat::kHardResetNoReply), static_cast<int>(askM4(a)));
    CHECK_EQ(1, g_m4.sends);
    CHECK_EQ(1, g_m4.disconnects);
    CHECK_EQ(static_cast<unsigned>(0x0100U), static_cast<unsigned>(g_m4.sent.addr));
    CHECK_EQ(0xFDU, static_cast<unsigned>(g_m4.sent.fblock));
    CHECK_EQ(0x04U, static_cast<unsigned>(g_m4.sent.inst));
    CHECK_EQ(0xC00U, static_cast<unsigned>(g_m4.sent.fkt));
    CHECK_EQ(0U, static_cast<unsigned>(g_m4.sent.op));
    CHECK_EQ(std::string("\xF4\x63\x11\x01", 4), g_m4.sent_data);

    a.push_back(unrelated);
    CHECK_EQ(static_cast<int>(plat::kHardResetNoReply), static_cast<int>(askM4(a)));
    a.push_back(pending);
    CHECK_EQ(static_cast<int>(plat::kHardResetPending), static_cast<int>(askM4(a)));
    a.push_back(ok);
    CHECK_EQ(static_cast<int>(plat::kHardResetAccepted), static_cast<int>(askM4(a)));
    a[2] = refused;
    CHECK_EQ(static_cast<int>(plat::kHardResetRefused), static_cast<int>(askM4(a)));
    CHECK_EQ(static_cast<int>(plat::kHardResetNotSent), static_cast<int>(askM4(a, -1)));
    // The library dropped the link: sent, unanswered, and no second disconnect.
    CHECK_EQ(static_cast<int>(plat::kHardResetNoReply), static_cast<int>(askM4(a, 0, -1)));
    CHECK_EQ(0, g_m4.disconnects);

    CHECK_EQ(0, plat::restartFallbackDelaySec(plat::kHardResetNotSent));
    CHECK_EQ(0, plat::restartFallbackDelaySec(plat::kHardResetRefused));
    CHECK_EQ(30, plat::restartFallbackDelaySec(plat::kHardResetNoReply));
    CHECK_EQ(120, plat::restartFallbackDelaySec(plat::kHardResetPending));
    CHECK_EQ(120, plat::restartFallbackDelaySec(plat::kHardResetAccepted));
}
#endif

int main() {
    return test_support::runAll("test_usb_update");
}
