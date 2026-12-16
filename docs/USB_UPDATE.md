# Updating from a USB stick

The first install, and the step up from `v0.3.1` or older, needs the ENET cable and SSH. From `v0.4.0` on (and from the test versions `v0.4.0-beta.3` and `beta.4`), later versions can be installed from a USB stick. Your settings and paired phones are kept.

1. Download `entrynav2-carplay-<version>.tar` from the [release page](https://github.com/oguzkarcan/EntryNav2-CarPlay/releases). Do not unpack it. A name like `entrynav2-carplay-<version> (1).tar` is fine, but it must start with `entrynav2-carplay-` and end with `.tar`. If there are several, the newest version is used. The `.tar.gz` file is only for SSH installs.
2. Copy it to the top folder of a FAT32 stick.
3. Park the car and keep the ignition on. Unplug the iPhone or wireless dongle and plug in the stick.
4. In the CarPlay menu in iDrive, select **Update from USB stick**. After the check, the row shows what it will install, for example *Install the update*.
5. Select the row again within 30 seconds to install. iDrive restarts by itself.

This has been tested on a simulated head unit, but nobody has confirmed it in a car yet. Keep the ENET cable around for now.

**The screen can stay black for about three minutes during the restart. This is normal: leave the ignition on and wait.** The update from `v0.4.0-beta.3` always restarts this slow way, because the installed version does the restart. From `v0.4.0-beta.4` on, the head unit is asked for a faster restart, and the slow one is used if that does not work. The faster restart has not been tried on every model yet. To always use the slow one, create the empty file `/var/local/data/CarPlay/fast_restart.disabled`.

Do not switch off the ignition or remove the stick while it installs. If the update is interrupted, plug the stick in again and select the row; it offers to finish the update.

The car only accepts files signed for this project, and checks before installing that the new programs can start on your head unit. The result is also written to `EntryCarPlay-update.txt` on the stick.

Some releases may also change files that a USB update cannot replace (the service file and udev rule). Their release notes will say so.

## For maintainers

```sh
python3 scripts/package_release.py --stage <install-root> \
    --sign-key <seed file outside the repository> --out entrynav2-carplay-<version>.tar
```

The public key is `kReleaseUpdateKeyHex` in `include/carplay/platform/usb_update.hpp`. Keep a backup of the seed file: without it, installed units can only be updated over SSH.
