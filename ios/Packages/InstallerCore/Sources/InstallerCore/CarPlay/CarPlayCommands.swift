import Foundation

/// Exact shell commands executed on the BMW HU_ENTRYNAV2 head unit.
/// Kept verbatim in sync with `README.md` and `scripts/deploy/install.sh`.
public enum CarPlayCommands {
    public static let remoteArchivePath = "/tmp/entrynav2-carplay.tar.gz"
    public static let remoteStageDir = "/tmp/carplay-stage"
    public static let remoteConfigDir = "/var/local/data/CarPlay"
    public static let remoteConfigPath = "/var/local/data/CarPlay/carplay.conf"
    public static let remoteConfigBackupPath = "/var/local/data/CarPlay/carplay.conf.bak"
    public static let remoteKillSwitchPath = "/var/local/data/CarPlay/killswitch"
    public static let remoteServiceStopPath = "/tmp/entry-carplay-service/STOP"
    public static let remoteAppLogPath = "/var/local/data/CarPlay/app.log"
    public static let remoteServiceLogPath = "/tmp/entry-carplay-service.log"

    public static let unpackStage =
        "mkdir -p /tmp/carplay-stage && rm -rf /tmp/carplay-stage/* && tar -xzf /tmp/entrynav2-carplay.tar.gz -C /tmp/carplay-stage"

    public static let compatCheck =
        "LD_LIBRARY_PATH=/usr/local/lib:/opt/hmi/lib:/usr/lib:/lib XDG_RUNTIME_DIR=/run/system/0 WAYLAND_DISPLAY=wayland-0 /tmp/carplay-stage/install-root/opt/carplay/carplayd --compat"

    public static let installDryRun =
        "sh /tmp/carplay-stage/deploy/install.sh --stage /tmp/carplay-stage/install-root --mode safe --dry-run"

    public static let installSafe =
        "sh /tmp/carplay-stage/deploy/install.sh --stage /tmp/carplay-stage/install-root --mode safe"

    public static let reboot = "systemctl reboot"

    public static let enableKillSwitch =
        "mkdir -p /var/local/data/CarPlay && touch /var/local/data/CarPlay/killswitch && ([ -d /tmp/entry-carplay-service ] && touch /tmp/entry-carplay-service/STOP || true)"

    public static let disableKillSwitch =
        "rm -f /var/local/data/CarPlay/killswitch /tmp/entry-carplay-service/STOP"

    public static let checkKillSwitchStatus =
        "[ -f /var/local/data/CarPlay/killswitch ] && echo ACTIVE || echo INACTIVE"

    public static func uninstallDryRun(keepData: Bool) -> String {
        keepData
            ? "sh /var/local/data/CarPlay/.install-backup/uninstall.sh --keep-data --dry-run"
            : "sh /var/local/data/CarPlay/.install-backup/uninstall.sh --dry-run"
    }

    public static func uninstall(keepData: Bool) -> String {
        keepData
            ? "sh /var/local/data/CarPlay/.install-backup/uninstall.sh --keep-data"
            : "sh /var/local/data/CarPlay/.install-backup/uninstall.sh"
    }

    public static let ensureConfigDirAndBackup =
        "mkdir -p /var/local/data/CarPlay && ([ -f /var/local/data/CarPlay/carplay.conf ] && cp -p /var/local/data/CarPlay/carplay.conf /var/local/data/CarPlay/carplay.conf.bak || true)"

    public static let checkConfigExists =
        "[ -f /var/local/data/CarPlay/carplay.conf ] && echo EXISTS || echo MISSING"

    public static let headUnitVersion = "cat /etc/version 2>/dev/null || echo unknown"
}
