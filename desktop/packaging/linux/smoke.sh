#!/bin/sh
# Starts an AppImage under Xvfb and checks that its window opens with WebKit running.
# Usage: smoke.sh <AppImage> [screenshot.xwd]    (needs xvfb, xwininfo; xwd for the screenshot)
# Without FUSE (containers) set APPIMAGE_EXTRACT_AND_RUN=1.
set -eu
app=$1
shot=${2:-}
log=$(mktemp)
Xvfb :77 -screen 0 1280x900x24 >/dev/null 2>&1 &
xvfb=$!
trap 'kill $pid $xvfb 2>/dev/null || true' EXIT
pid=
export DISPLAY=:77
unset WAYLAND_DISPLAY
sleep 2
"$app" >"$log" 2>&1 &
pid=$!
n=0
until xwininfo -root -tree | grep -q '"EntryNav2 CarPlay Installer"' \
        && grep -lq WebKitWebProces /proc/[0-9]*/comm 2>/dev/null; do
    n=$((n + 1))
    if [ $n -gt 30 ] || ! kill -0 $pid 2>/dev/null; then
        echo "FAILED: no window"; cat "$log"; exit 1
    fi
    sleep 1
done
sleep 5
kill -0 $pid || { echo "FAILED: the app stopped"; cat "$log"; exit 1; }
[ -z "$shot" ] || xwd -root -silent -out "$shot"
cat "$log"
echo "ok: window open, WebKit running"
