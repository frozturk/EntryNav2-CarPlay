# EntryNav2-CarPlay iOS Installer Plan

An iOS app (Swift + SwiftUI) that installs and manages `EntryNav2-CarPlay` directly from an iPhone over a USB-C or Lightning Ethernet adapter + BMW ENET cable, without needing a PC.

## Scope

- **Two tabs only:** **CarPlay** and **SSH**. (Android Auto is out of scope — CarPlay users are on iPhone, and Android Auto already has its own Android installer.)
- **Official releases only:** downloads the latest release archive (`entrynav2-carplay-v*-armhf.tar.gz`) and `SHA256SUMS` from `oguzkarcan/EntryNav2-CarPlay` GitHub Releases, verifies SHA-256 before uploading anything to the car, and never bundles binaries in the app.
- **Exact README commands:** every remote command matches `README.md` and `scripts/deploy/install.sh` verbatim.

## Safety Invariants

1. **Read-only checks first:** `--compat` and `--dry-run` always run before `--mode safe`.
2. **Hard stop on `@block`:** if `--compat` prints any `@block` marker, installation is blocked.
3. **Explicit confirmation:** every step that writes to the head unit (`install.sh --mode safe`, `systemctl reboot`, kill switch, `uninstall.sh`, `carplay.conf` save) requires user confirmation.
4. **TOFU SSH host key pinning:** first connection displays the server's SHA-256 host key fingerprint for user approval; any subsequent key change refuses the connection.
5. **No hardcoded passwords:** the root password is never stored in the repo. Optional local persistence uses iOS Keychain with `kSecAttrAccessibleWhenUnlockedThisDeviceOnly` (excluded from iCloud and device backups).
6. **Redacted diagnostics:** exported bug-report bundles redact VINs, MAC addresses (colon, dash, bare, BlueZ `dev_`), `fe80::` IPv6 link-local addresses, Wi-Fi credentials (`ssid=`, `passwd=`, `psk=`), UDIDs, and non-`169.254.x.x` IPv4 addresses.

## Architecture

```
ios/
├── Packages/
│   └── InstallerCore/          # Pure Swift package (macOS + iOS, tested via `swift test`)
│       ├── Sources/InstallerCore/
│       │   ├── Models/         # ConnectionConfig, HostKeyRecord, ReleaseAsset
│       │   ├── SSH/            # SSHTransport protocol, HeadUnitDiscovery
│       │   ├── CarPlay/        # CarPlayCommands, CompatParser, CarPlayInstaller, CarPlayConfig
│       │   └── Diagnostics/    # LogRedactor, DiagnosticReport
│       └── Tests/InstallerCoreTests/
├── EntryNav2Installer/         # SwiftUI iOS 16+ app target
│   ├── App/                    # EntryNav2InstallerApp, RootTabView, Info.plist
│   ├── Services/               # CitadelSSHClient, KeychainStore, ReleaseDownloader, NetworkMonitor
│   ├── ViewModels/             # InstallerViewModel, ConfigEditorViewModel, SSHTerminalViewModel
│   └── Views/                  # CarPlayTabView, SSHTabView, ConfigEditorView, DiagnosticsView, HelpView, HostKeySheet
└── project.yml                 # XcodeGen spec for generating EntryNav2Installer.xcodeproj
```

## Distribution

- **Sideloading (free):** `.github/workflows/ios.yml` builds an unsigned `.ipa` artifact installable via AltStore, SideStore, or Sideloadly.
- **TestFlight / App Store (optional):** maintainer can sign the Xcode project with an Apple Developer team ID.
