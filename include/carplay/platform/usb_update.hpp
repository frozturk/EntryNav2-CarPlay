// EntryNav2-CarPlay signed USB update verifier and atomic power-loss-resumable installer.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Archive contract (produced by `scripts/package_release.py`):
//   * Uncompressed USTAR `.tar` named `entrynav2-carplay-<version>.tar` at USB stick root
//   * Top-level folder `entrynav2-carplay-<version>/` containing:
//       - `UPDATE`: manifest (`entrynav2-carplay update 1`, `version <semver>`, `file <mode> <size> <sha256> <relpath>`)
//       - `UPDATE.sig`: 64-byte Ed25519 signature over `UPDATE` (verified via Monocypher)
//       - Payload files strictly inside `opt/carplay/` and `opt/hmi/data/ro/Plugins/EntryCarPlay/`
//
// Everything is read once into memory and fully verified (signature, hashes, ARM32 ELF/ABI)
// before mounting `/` read-write. Staging writes `<dst>.new`, verifies read-back SHA-256,
// persists `/var/local/data/CarPlay/update-pending`, and atomically renames one by one.

#ifndef CARPLAY_PLATFORM_USB_UPDATE_HPP
#define CARPLAY_PLATFORM_USB_UPDATE_HPP

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace carplay {
namespace platform {

static const char kUpdateArchivePrefix[] = "entrynav2-carplay-";
static const char kUpdateManifestHeader[] = "entrynav2-carplay update 1";
static const char kUpdateProgramDir[] = "opt/carplay";
static const char kUpdatePluginDir[] = "opt/hmi/data/ro/Plugins/EntryCarPlay";
static const char kEntryNav2Interpreter[] = "/lib/ld-linux-armhf.so.3";
static const size_t kUpdateMaxArchiveBytes = 32U * 1024U * 1024U;
static const size_t kUpdateMaxFileBytes = 16U * 1024U * 1024U;
static const size_t kUpdateMaxManifestBytes = 16U * 1024U;
static const size_t kUpdateMaxFileCount = 64U;

enum UsbUpdateResult {
    kUpdateNewer = 0,
    kUpdateOlder = 1,
    kUpdateReinstall = 2,
    kUpdatePending = 3,
    kUpdateUpToDate = 4,
    kUpdateNoStick = 5,
    kUpdateNoPackage = 6,
    kUpdateInvalid = 7,
    kUpdateIncompatible = 8,
    kUpdateBusy = 9,
    kUpdateNotInstalled = 10,
    kUpdateIncomplete = 11,
    kUpdateFailed = 12,
    kUpdateInstalled = 13
};

struct Ed25519PublicKeyBytes {
    uint8_t bytes[32];
};

struct UstarEntry {
    std::string name;
    bool is_dir;
    size_t data_offset;
    size_t size;

    UstarEntry() : name(), is_dir(false), data_offset(0U), size(0U) {}
};

struct UpdateManifestFile {
    std::string rel_path;  // e.g. "opt/carplay/carplayd"
    unsigned mode;         // 0644 or 0755
    size_t size;
    std::string sha256_hex;

    UpdateManifestFile() : rel_path(), mode(0U), size(0U), sha256_hex() {}
};

struct UpdateManifest {
    std::string version;
    std::vector<UpdateManifestFile> files;
};

struct VerifiedUpdatePackage {
    UpdateManifest manifest;
    std::string manifest_text;
    std::vector<uint8_t> signature;
    std::vector<std::string> contents;  // aligned 1:1 with manifest.files
};

// ---- Pure SemVer, USTAR, manifest, hash, signature, and ELF helpers ----
bool isValidSemVer(const std::string& version);
int compareSemVer(const std::string& a, const std::string& b);

bool parseUstarArchive(const std::string& archive,
                       std::vector<UstarEntry>& entries_out,
                       std::string& error_out);

bool parseUpdateManifest(const std::string& text,
                         UpdateManifest& out,
                         std::string& error_out);

std::string computeSha256Hex(const void* data, size_t len);
bool verifyEd25519AnyKey(const std::string& message,
                         const std::vector<uint8_t>& signature,
                         const std::vector<Ed25519PublicKeyBytes>& keys);
bool parseHexPublicKey32(const std::string& hex, Ed25519PublicKeyBytes& out);

bool checkArm32ElfForEntryNav2(const std::string& bytes,
                               bool is_shared_lib,
                               std::string& error_out);

bool verifyUpdateArchive(const std::string& archive,
                         const std::vector<Ed25519PublicKeyBytes>& trusted_keys,
                         VerifiedUpdatePackage& pkg_out,
                         std::string& error_out,
                         bool check_arm_elf = true);

/// Public half of the key that signs the release archives (entrynav2-carplay-<version>.tar).
static const char* const kReleaseUpdateKeyHex =
    "9871fe24b4edf1fa280103ab6a7fba090baa5ddbc5d12f08d593397f56b53332";

/// Loads trusted Ed25519 update public keys (built-in + optional `<data_dir>/update-pubkey.hex`).
std::vector<Ed25519PublicKeyBytes> loadTrustedUpdateKeys(const std::string& data_dir);

/// Finds the newest valid archive among the `entrynav2-carplay-*.tar` files of `stick_root`. The
/// rest of the name is free ("... (1).tar"): the version is the signed one inside the file.
/// Returns kUpdateNewer when one was found (whatever its version), else kUpdateNoPackage, kUpdateInvalid or kUpdateIncompatible.
UsbUpdateResult selectUpdateArchive(const std::string& stick_root,
                                    const std::vector<Ed25519PublicKeyBytes>& trusted_keys,
                                    VerifiedUpdatePackage& pkg_out,
                                    std::string& error_out);

/// Missing libraries, versions and symbols in the output of the dynamic loader's trace mode.
/// `program` is replaced by "<program>" so that two copies of a file can be compared.
std::vector<std::string> loaderProblems(const std::string& output, const std::string& program);

/// Asks the unit's loader, without running anything, whether the new programs would start. A
/// problem the installed copy has too does not count. The files are placed below `tmp_dir`.
UsbUpdateResult checkPrograms(const VerifiedUpdatePackage& pkg,
                              const std::string& target_root,
                              const std::string& loader,
                              const std::string& tmp_dir,
                              std::string& error_out);

/// Stages `.new` files, reads back & verifies SHA-256, persists pending-swap list, and renames
/// atomically into `target_root` (`"/"` on car, temp dir in unit tests).
UsbUpdateResult applyVerifiedUpdateToRoot(const VerifiedUpdatePackage& pkg,
                                          const std::string& target_root,
                                          const std::string& pending_file,
                                          std::string& report_out);

/// Finishes any power-interrupted swap recorded in `pending_file`.
UsbUpdateResult finishPendingUpdateInRoot(const std::string& target_root,
                                          const std::string& pending_file,
                                          std::string& report_out);

/// CLI helper entry points (`carplayd --check-update` / `carplayd --install-update`).
int checkUpdateFromUsbMain(const std::string& data_dir);
int installUpdateFromUsbMain(const std::string& data_dir);

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_USB_UPDATE_HPP
