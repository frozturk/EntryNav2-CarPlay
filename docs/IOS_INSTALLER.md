# EntryNav2-CarPlay iOS Installer Guide

Install, configure, and troubleshoot `EntryNav2-CarPlay` directly from your iPhone over an ENET cable — no laptop required.

## Requirements

- **iPhone** running iOS 17 or later
- **USB-C or Lightning to Ethernet adapter** + **BMW ENET cable**
- **Root SSH access** on your BMW `HU_ENTRYNAV2` (`root@169.254.1.0`) — this app does not unlock SSH on locked head units

## Getting the App

1. **Sideloading (free):** Sign in to GitHub, open the newest successful [iOS Installer CI run](https://github.com/oguzkarcan/EntryNav2-CarPlay/actions/workflows/ios.yml?query=is%3Asuccess), and download `EntryNav2Installer-unsigned-ipa` under **Artifacts**. Unzip it and install the `.ipa` file with **AltStore**, **SideStore**, or **Sideloadly**. GitHub deletes these builds after 14 days; if none is left, build the app from source.
2. **Build from source with Xcode:**
   ```sh
   brew install xcodegen
   cd ios
   xcodegen generate
   open EntryNav2Installer.xcodeproj
   ```
   Select your Apple Development signing team in Xcode and run on your iPhone.

## Step-by-Step Car Install

1. **While online (Wi-Fi / cellular):** Open the **CarPlay** tab and tap **Download & Verify Latest Release**. The app fetches the latest official archive and `SHA256SUMS` from `oguzkarcan/EntryNav2-CarPlay` and verifies the SHA-256 digest.
2. **In the car:** Turn ignition ON, connect the ENET cable to the OBD-II port and your iPhone's Ethernet adapter.
   - iOS automatically assigns a `169.254.x.x` link-local address (check **Settings → Ethernet**).
   - If auto-IP does not reach `169.254.1.0`, set **Configure IP → Manual**: IP `169.254.1.50`, Subnet Mask `255.255.0.0`, Router empty.
3. **Connect:** Enter your head unit root SSH password (optional device-only Keychain save; never synced to iCloud) and tap **Connect**. On first connect, verify and pin the SHA-256 SSH host key fingerprint.
4. **Guided Install:** Tap **Run Guided Install**:
   - Uploads & unpacks to `/tmp/carplay-stage`
   - Runs `carplayd --compat` (**aborts automatically on any `@block`**)
   - Runs `install.sh --mode safe --dry-run`
   - Prompts for confirmation, then runs `install.sh --mode safe`
   - Prompts for confirmation, then runs `systemctl reboot` (~3 min reboot required)
5. **Configure & Manage:** Use **Edit `carplay.conf`** (shows a diff and saves `carplay.conf.bak` before writing), **Kill Switch**, **Uninstall**, **Redacted Diagnostic Report**, or the **SSH** tab for shell access.

## Troubleshooting

- **Cannot reach `169.254.1.0`:** Confirm **Local Network** permission is enabled for the app in iOS Settings, and verify the Ethernet interface is up under **Settings → Ethernet**.
- **Host key mismatch error:** The app refuses to connect if the head unit's SSH host key changes after initial pinning. Only reset the pinned key if you intentionally reflashed or replaced the head unit.
