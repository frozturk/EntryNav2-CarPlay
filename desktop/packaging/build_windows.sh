#!/usr/bin/env bash
# Builds the portable Windows .exe. It carries Microsoft's small WebView2 bootstrapper for
# computers without WebView2 (Windows 11 and updated Windows 10 already have it).
# Usage: packaging/build_windows.sh <version>
# Runs on Windows (Git Bash), macOS or Linux with Go and the Wails CLI.
set -euo pipefail
. "$(dirname "$0")/common.sh" "${1:-}"

wails_build -platform windows/amd64 -webview2 embed

EXE="$OUT/$NAME-$VERSION-windows-amd64.exe"
mv -f "$STAGE/packaging/bin/$NAME.exe" "$EXE"
ls -l "$EXE"
