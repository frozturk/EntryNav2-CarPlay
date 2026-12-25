# Shared by every command the app runs on the head unit (BusyBox 1.21 ash).
# CARPLAY_ROOT is not set on a real unit. Tests use it to work in a temporary directory, in the same
# way as install.sh and uninstall.sh.
# The BusyBox on the unit has no "head -c" and no "head -N". Do not use head, tail, nohup, setsid,
# timeout or readlink here.
R=${CARPLAY_ROOT:-}
R=${R%/}
PATH=${PATH:-/usr/bin:/bin}:/usr/sbin:/sbin:/usr/bin:/bin
export PATH
umask 022

DATA_REL=var/local/data/CarPlay
OPT_REL=opt/carplay
PLUGIN_REL=opt/hmi/data/ro/Plugins/EntryCarPlay
SERVICE_REL=etc/systemd/system/entry-carplay.service
UDEV_REL=etc/udev/rules.d/99-ipod_entrycarplay-usbcfg.rules
DATA=$R/$DATA_REL
BACKUP=$DATA/.install-backup
STAGE=$R/tmp/carplay-stage
ARCHIVE=$R/tmp/carplay-upload.tar.gz
SAVED=$R/tmp/carplay-settings
JOB=$R/tmp/carplay-installer
LOCK=$R/tmp/carplay-installer.lock
CARLIBS=/usr/local/lib:/opt/hmi/lib:/usr/lib:/lib

have_install() {
    [ -f "$BACKUP/manifest.txt" ] || [ -e "$R/$OPT_REL/carplayd" ] || [ -d "$R/$PLUGIN_REL" ]
}

# The uninstall script that belongs to the installed version. Without it, the staged one.
pick_uninstaller() {
    if [ -f "$BACKUP/uninstall.sh" ] && grep -q -e '--keep-data' "$BACKUP/uninstall.sh"; then
        echo "$BACKUP/uninstall.sh"
    else
        echo "$STAGE/deploy/uninstall.sh"
    fi
}

# A process id can be used again by another program, so look at the command line too.
pid_is_job() {
    case "$1" in
        ''|*[!0-9]*) return 1 ;;
    esac
    kill -0 "$1" 2>/dev/null || return 1
    if [ -r "/proc/$1/cmdline" ]; then
        tr '\000' ' ' < "/proc/$1/cmdline" 2>/dev/null | grep -q carplay-installer || return 1
    fi
    return 0
}

lock_pid() {
    cat "$LOCK/pid" 2>/dev/null
}

job_running() {
    [ -d "$LOCK" ] || return 1
    _jr=$(lock_pid)
    if [ -z "$_jr" ]; then
        # The lock is there, its pid file is written a moment later.
        sleep 1
        [ -d "$LOCK" ] || return 1
        _jr=$(lock_pid)
    fi
    pid_is_job "$_jr"
}

digest() {
    if command -v sha256sum >/dev/null 2>&1; then
        echo "sha256 $(sha256sum < "$1")"
    elif command -v md5sum >/dev/null 2>&1; then
        echo "md5 $(md5sum < "$1")"
    else
        echo "size $(wc -c < "$1")"
    fi
}

same() {
    [ -f "$1" ] && [ -f "$2" ] || return 1
    if command -v cmp >/dev/null 2>&1; then
        cmp -s "$1" "$2"
    else
        [ "$(digest "$1")" = "$(digest "$2")" ]
    fi
}
