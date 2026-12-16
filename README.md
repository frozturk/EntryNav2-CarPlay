<div align="center">

<img src="docs/images/carplay-live.jpg" alt="Apple CarPlay running natively on a BMW F20 EntryNav2 iDrive screen" width="90%">

# Apple CarPlay for BMW and MINI (EntryNav2 / EntryEvo)

**Apple CarPlay for BMW and MINI cars with the EntryNav2 (`HU_ENTRYNAV2`) head unit, over USB or wireless.**<br>
No MMI box and no extra screen. Runs alongside the car's own Bluetooth and [`EntryNav2-Android-Auto`](https://github.com/Jiraiya43/EntryNav2-Android-Auto).

[![CI](https://github.com/oguzkarcan/EntryNav2-CarPlay/actions/workflows/ci.yml/badge.svg)](https://github.com/oguzkarcan/EntryNav2-CarPlay/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/oguzkarcan/EntryNav2-CarPlay?sort=semver)](https://github.com/oguzkarcan/EntryNav2-CarPlay/releases)
[![Downloads](https://img.shields.io/github/downloads/oguzkarcan/EntryNav2-CarPlay/total?color=success)](https://github.com/oguzkarcan/EntryNav2-CarPlay/releases)
[![License](https://img.shields.io/badge/license-GPL--3.0--or--later-blue)](LICENSE)
[![Sponsor](https://img.shields.io/badge/Sponsor-GitHub-EA4AAA?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/oguzkarcan)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-support-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/oguzkarcan)

[Quick start](#quick-start) · [Versions](#versions) · [Installation](#installation) · [Building](#building-from-source) · [Support](#support) · [Acknowledgements](#acknowledgements)

</div>


> **📱 iPhone app in the works:** I'm building an app that installs CarPlay on the head unit straight from an iPhone, and I would like to publish it on the App Store. Apple charges $99 a year for a developer account, so [donations](#support) will go toward that first. The app is not ready yet, and Apple has to approve it, so I can't promise a release or a date.

## Features

- **USB CarPlay:** works on the reference car, with the controller, steering wheel buttons and reversing camera.
- **Wireless CarPlay:** built in, but still being tested. Needs a head unit with Wi-Fi. Support for 2-in-1 wireless CarPlay USB dongles is in the [test version](#versions).
- **Native controls:** the iDrive controller on F- and G-series, hard keys, touchscreen, and a short press on the steering wheel voice button for Siri. A long press still opens the car's own voice control.
- **Fits into iDrive:** opens from **Media → Apple CarPlay**, steps aside for the reversing camera and parking sensors, and can be installed next to Android Auto.
- **Cluster arrows:** turn arrows from Apple Maps in the instrument cluster on F-series cars with the 6WA display. Waze does not send the data this needs. Still being tested on the road.
- **Logs on a USB stick:** copy logs from the iDrive menu, no laptop needed.
- **Reversible:** the installer backs up every file it changes, and `uninstall.sh` puts them back.

## Buttons

| Button | What it does |
|---|---|
| **MEDIA**, two quick presses | Goes back to CarPlay while it is connected in the background |
| **MENU** or **OPTION** | Leaves CarPlay and shows iDrive. CarPlay stays connected |
| Steering wheel voice button, short press | Siri |
| Steering wheel voice button, long press | The car's own voice control |

## Screenshots

| iDrive Media menu with Android Auto and CarPlay | CarPlay menu |
| :---: | :---: |
| ![iDrive Media Menu with Android Auto and Apple CarPlay](docs/images/idrive-media-coexistence.jpg) | ![EntryCarPlay iDrive Menu](docs/images/idrive-carplay-menu.jpg) |

## Quick start

**You need:** a BMW or MINI with the EntryNav2 (EntryEvo, `HU_ENTRYNAV2`) head unit, root SSH access to it, an ENET cable, and a USB **data** cable for the iPhone.

1. **Download** `entrynav2-carplay-v0.3.1-armhf.tar.gz` from the [latest release](https://github.com/oguzkarcan/EntryNav2-CarPlay/releases/latest).
2. **Install** it over SSH with the [steps below](#installation). Park the car and keep the ignition on.
3. **For USB:** open **Media → Apple CarPlay**, turn on *USB cable instead of wireless*, and plug in the iPhone.<br>
   **For wireless:** leave that option off and change `wireless=0` to `wireless=1` in `/var/local/data/CarPlay/carplay.conf`.
4. Select **Start Apple CarPlay**.

**No sound?** Pair the iPhone with the car's Bluetooth and add `audio_output=bluetooth` to `carplay.conf`. The test version does this by default.

More settings are in [docs/CONNECTIVITY.md](docs/CONNECTIVITY.md).

## Versions

| | |
|---|---|
| **Stable** | [`v0.3.1`](https://github.com/oguzkarcan/EntryNav2-CarPlay/releases/tag/v0.3.1), recommended for most people |
| **Test version** | [`v0.4.0-beta.4`](https://github.com/oguzkarcan/EntryNav2-CarPlay/releases/tag/v0.4.0-beta.4) adds support for 2-in-1 wireless CarPlay dongles ([#10](https://github.com/oguzkarcan/EntryNav2-CarPlay/issues/10)), BMW's own call window while the phone rings ([#12](https://github.com/oguzkarcan/EntryNav2-CarPlay/issues/12)), and updates from a USB stick. The dongle support was tried briefly in one car; the rest has not been tried in a car yet. Use it only while parked. |

Head unit restarts have been reported by some users ([#11](https://github.com/oguzkarcan/EntryNav2-CarPlay/issues/11)). If it happens to you, please send the logs.

The development history is in [PROGRESS.md](PROGRESS.md).

## Installation

Park the car and leave the ignition on until the head unit has restarted.

### First install

On your computer, in the folder with the downloaded file:

```sh
mkdir -p carplay-stage
tar -xzf entrynav2-carplay-v0.3.1-armhf.tar.gz -C carplay-stage
ssh root@169.254.1.0 'mkdir -p /tmp/carplay-stage'
scp -r carplay-stage/install-root carplay-stage/deploy root@169.254.1.0:/tmp/carplay-stage/
```

If `scp` complains about `sftp`, use `scp -O -r` instead.

Then run these one at a time:

```sh
# 1. Check the head unit. Changes nothing. Stop here if a line starts with @block.
ssh root@169.254.1.0 '
  LD_LIBRARY_PATH=/usr/local/lib:/opt/hmi/lib:/usr/lib:/lib \
  XDG_RUNTIME_DIR=/run/system/0 WAYLAND_DISPLAY=wayland-0 \
  /tmp/carplay-stage/install-root/opt/carplay/carplayd --compat
'

# 2. Show what would be installed. Changes nothing.
ssh root@169.254.1.0 'sh /tmp/carplay-stage/deploy/install.sh --stage /tmp/carplay-stage/install-root --mode safe --dry-run'

# 3. Install and restart.
ssh root@169.254.1.0 'sh /tmp/carplay-stage/deploy/install.sh --stage /tmp/carplay-stage/install-root --mode safe && systemctl reboot'
```

The screen can stay black for about three minutes during the restart. This is normal.

### Update

- **From `v0.4.0-beta.3` or newer:** use a USB stick. Settings are kept. See [the steps](https://github.com/oguzkarcan/EntryNav2-CarPlay/blob/v0.4.0-beta.4/docs/USB_UPDATE.md).
- **From an older version:** note down your settings, [uninstall](#uninstall) the old version without restarting, then follow [First install](#first-install) with the new file. Uninstalling resets your CarPlay settings.

### Uninstall

Run on the head unit:

```sh
sh /var/local/data/CarPlay/.install-backup/uninstall.sh --dry-run   # shows what it will do
sh /var/local/data/CarPlay/.install-backup/uninstall.sh
systemctl reboot
```

### Turn CarPlay off without uninstalling

Select **Stop Apple CarPlay** in the menu. To also keep it from starting again, run this on the head unit:

```sh
touch /var/local/data/CarPlay/killswitch   # delete this file to allow CarPlay again
kill $(pidof carplayd)                     # stops it now, if it is running
```

### Collecting logs for bug reports

Easiest way: turn on **Keep logs** in the CarPlay menu, repeat the problem, plug in a FAT32 USB stick, and select **Copy logs to USB stick**.

Over SSH:

```sh
scp root@169.254.1.0:/var/local/data/CarPlay/app.log .
scp root@169.254.1.0:/var/local/data/CarPlay/carplayd.log .   # only there if Keep logs was on
scp root@169.254.1.0:/tmp/entry-carplay-service.log .
```

> [!CAUTION]
> Before posting logs publicly, remove VINs, Bluetooth/Wi-Fi MACs, device names, serial numbers, UDIDs, keys, and IP addresses other than `169.254.x.x`.

## How it works

```mermaid
flowchart LR
    P[iPhone]
    subgraph HU[BMW HU_ENTRYNAV2]
        A[iDrive Plugin<br/>libEntryCarPlay.so] --> D[Daemon<br/>carplayd]
        D --> V[Hardware H.264<br/>libxsvideo + omapdrm + LayerManager]
        I[ZBE3, Touch, Steering Wheel] --> D
    end
    P -- USB iAP2 + CDC-NCM / BT + Wi-Fi --> D
    D -- MOST HUD_Terminal --> K[6WA Cluster]
```

- **Protocol core** (`src/core/`, `include/carplay/`): C++11 (`-std=gnu++0x`, GCC 4.7 compatible) iAP2, USBMUX/Lockdown, HAP/AirPlay crypto (vendored Monocypher 4.0.3), RTSP/bplist/TLV8, HID, H.264 screen stream, and audio/NTP.
- **Platform & HMI layer** (`src/platform/`, `src/hmi/`, `src/daemon/`, `hmiapp/`): `dlopen()`-only bindings for `libxsvideo`, `omapdrm`, `LayerManager`, `libvmostclient`, `libasound`, `usbfs`/TAP, ALPS SPP, `wland`, `/dev/i2c-0` MFi coprocessor, and the `HmiMain3D` RHMI plugin.

## Building from source

No BMW headers or car sysroot are required to build (all vehicle libraries are loaded via `dlopen()`). See [docs/BUILD.md](docs/BUILD.md) for Linux, Windows, Docker Debian 7 `wheezy` (GCC 4.7.2 ARMv7), and fuzzing details.

```sh
make test-host                                           # build & run the host tests
make arm-daemon arm-hmiapp                               # cross-compile ARMv7 binaries (GCC 4.7.2 armhf)
make BUILD_DIR=build/arm-entrynav2 hmiapp-res install-layout
```

## Support

EntryNav2-CarPlay is free and open source. If it helped you and you would like to support ongoing development and vehicle testing:

[![GitHub Sponsors](https://img.shields.io/badge/Sponsor%20on-GitHub%20Sponsors-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white)](https://github.com/sponsors/oguzkarcan)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-oguzkarcan-FFDD00?style=for-the-badge&logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/oguzkarcan)

## Acknowledgements

- **[EntryNav2-Android-Auto](https://github.com/Jiraiya43/EntryNav2-Android-Auto)** by **Jiraiya43** (`PolyForm-Noncommercial-1.0.0`) — huge thanks for the foundational `HU_ENTRYNAV2` research and platform integration reference: RHMI HMI plugin ABI, Wayland/IVI Volume Pill overlay, vehicle coding auto-detection, safe-mode deployment guards, 6WA/KOMBI MOST navigation integration, and VMOST/ALPS/OMAP platform bindings.
  > Required Notice: Copyright (c) 2026 Jiraiya43 - EntryNav2 (EntryEvo) Android Auto
- **[LIVI](https://github.com/f-io/LIVI)** by Lasse Heitgres (`GPL-3.0-or-later`) — the original CarPlay stack that the CarPlay protocol code here derives from.

## License & Disclaimer

© 2026 Oğuz Karcan. EntryNav2-CarPlay is released under the **[GNU General Public License v3.0 or later](LICENSE)**, with one exception:

> **Not for commercial use as a whole:** some files in the BMW platform layer derive from [EntryNav2-Android-Auto](https://github.com/Jiraiya43/EntryNav2-Android-Auto) by Jiraiya43 and stay under the PolyForm Noncommercial License 1.0.0, until the author agrees to GPL-3.0 relicensing or the files are rewritten. Each of those files says so in its header.

The CarPlay core derives from LIVI (GPL-3.0-or-later) through xcertplay and DiPlay. All third-party notices are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

> Required Notice: Copyright (c) 2026 Oğuz Karcan - EntryNav2-CarPlay

Apple, CarPlay, and iPhone are registered trademarks of Apple Inc. BMW, MINI, and iDrive are registered trademarks of BMW AG. This software comes as is, without warranty; use it only on a vehicle you own or have permission to modify.
