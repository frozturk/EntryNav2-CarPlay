# EntryNav2 CarPlay Installer for Windows, macOS and Linux

A desktop app that installs, updates and removes `EntryNav2-CarPlay` on the head unit over an ENET cable, without a terminal.

> [!WARNING]
> **This app is new and has not been tested in a car yet.** The proven way is still the [installation over SSH](../README.md#installation).

## What you need

- A BMW or MINI with the EntryNav2 (`HU_ENTRYNAV2`) head unit
- **Root SSH access that already works.** The app does not open SSH. If SSH is closed, it only tells you so.
- An ENET cable, and a USB network adapter if the laptop has no network port
- Windows 10 or 11 (64-bit Intel/AMD), macOS 13 or newer, or a current 64-bit Intel/AMD Linux

## Download

When a version is out, you find it under [Releases](https://github.com/oguzkarcan/EntryNav2-CarPlay/releases) with the name *Desktop installer*. It is never the release marked "Latest": that one is the CarPlay package for the head unit.

| System | File |
|---|---|
| Windows | `EntryNav2-CarPlay-Installer-VERSION-windows-amd64.exe` |
| macOS | `EntryNav2-CarPlay-Installer-VERSION-macos-universal.dmg` |
| Linux | `EntryNav2-CarPlay-Installer-VERSION-linux-amd64.AppImage` |

The app uses the `-macos-universal.zip` and `installer-update.json` files for its own updates. You do not need them.

## First start

The app has no paid Apple or Microsoft certificate, so the system warns you once. Only continue if you downloaded it from the page above.

### Windows

There is nothing to install: put the `.exe` in a folder of your choice and open it.

1. If "Windows protected your PC" appears, select **More info**, then **Run anyway**.
2. If the app offers to install WebView2, accept. This is a part of Windows that some computers do not have, and it needs internet.
3. If the firewall asks, allow access.

### macOS

1. Open the `.dmg` and **drag the app to Applications first**. Started from the `.dmg` or the Downloads folder, the app cannot update itself.
2. Open the app from Applications. macOS blocks it. Close the message.
3. Go to **System Settings > Privacy & Security**, scroll down and select **Open Anyway**.
4. If macOS asks whether the app may find devices on the local network, select **Allow**. Without it the app cannot reach the car. You can change it later under **Privacy & Security > Local Network**.

### Linux

```sh
chmod +x EntryNav2-CarPlay-Installer-*.AppImage
./EntryNav2-CarPlay-Installer-*.AppImage
```

The app needs **WebKitGTK 4.1** from your distribution. The standard Ubuntu desktop already has it. If it is missing, the app shows the command for your system:

| Distribution | Command |
|---|---|
| Ubuntu 22.04 or newer, Debian 12 or newer, Mint | `sudo apt install libwebkit2gtk-4.1-0` |
| Fedora | `sudo dnf install webkit2gtk4.1` |
| Arch | `sudo pacman -S webkit2gtk-4.1` |
| openSUSE | `sudo zypper install libwebkit2gtk-4_1-0` |

Older systems (glibc before 2.35) do not work. If you see an error about FUSE, start the app with `APPIMAGE_EXTRACT_AND_RUN=1` in front of the command.

## At home

There is often no internet in the car. Open **Versions** and select **Download for offline use** for the version you want. *Stable* is right for most people.

## In the car

1. Park the car in P and switch the ignition on. Connect a charger if you have one.
2. Plug the ENET cable into the diagnostic (OBD) socket and into the computer. Turn off any VPN.
3. Under **Connection** the app looks for the head unit. If it does not find it, type the address, usually `169.254.1.0`.
4. The usual password is already filled in. If yours is different, change it. Select **Connect**.
5. Under **Compatibility** select **Check now**. If the check says no, the app does not install that version.
6. Under **Versions** select **Install** and confirm. Leave the cable and the ignition as they are until it is finished. Your CarPlay settings are kept.
7. Restart the head unit when the app offers it. **The screen can stay black for about three minutes.** This is normal.

If the connection is lost during the installation, do not restart the head unit. It finishes by itself. Wait two minutes and connect again.

## App updates

**About > Check for updates** looks for a new version of the app itself. The app checks the signature of the update, replaces itself and starts again.

If it says that it cannot update itself here, move it to a normal folder (on macOS: Applications), or download the new version by hand.

## Logs

**Logs > Save logs** saves a ZIP file on your computer. Turn on **Keep logs** in the CarPlay menu in the car first, then repeat the problem.

The app removes MAC addresses, the VIN and phone names. Still look through the files before you post them.

## For maintainers

### Build

Everything is in `desktop/packaging/`. CI (`.github/workflows/desktop.yml`) runs the same scripts. The results are in `desktop/packaging/bin/`.

```sh
desktop/packaging/build_macos.sh 1.2.3      # on macOS
desktop/packaging/build_windows.sh 1.2.3    # on Windows (Git Bash), macOS or Linux
desktop/packaging/build_linux.sh 1.2.3      # on an Intel/AMD computer with Docker
```

macOS and Windows builds need Go and the Wails CLI in the version from `desktop/go.mod`:

```sh
go install github.com/wailsapp/wails/v2/cmd/wails@v2.17.4
```

The AppImage does not contain WebKitGTK on purpose. WebKitGTK starts helper programs from a fixed path and must fit the graphics driver, so bundled copies break on newer distributions.

On an ARM computer, for example a newer Mac, `build_linux.sh 1.2.3 arm64` makes an AppImage for tests.

### Signing key

App updates are signed with our own key. This is not an Apple or Windows certificate. The public key is in `desktop/internal/selfupdate/pubkey.txt`. The private key is never in the repository.

**Once:** save the private key file as the repository secret `INSTALLER_SIGN_KEY`, and keep a safe copy of the file.

```sh
gh secret set INSTALLER_SIGN_KEY < PRIVATE_KEY_FILE
```

**Only if the key is lost or leaked,** make a new one. Installed apps then cannot update any more and everybody has to download the app again.

```sh
cd desktop
go run ./cmd/signupdate keygen -out ~/installer-sign-key.txt    # a file outside the repository
```

This prints the new public key. Replace the old one in `pubkey.txt`, commit it, and set the secret again.

### Release

1. Test the build in a car.
2. Push a tag. A version with a suffix, for example `installer-v0.1.0-beta.1`, becomes a pre-release.
   ```sh
   git tag installer-v0.1.0
   git push origin installer-v0.1.0
   ```
3. CI tests, builds, signs and creates a **draft** release with all files and `SHA256SUMS`. It stops if the secret or the public key is missing.
4. Edit the text of the draft, then publish it with this command:
   ```sh
   gh release edit installer-v0.1.0 --draft=false --latest=false
   ```

> [!CAUTION]
> An app release must never become the "latest" release. The README and the iPhone app use `releases/latest` to find the CarPlay package for the head unit. If you publish on the website, turn off **Set as the latest release**.
