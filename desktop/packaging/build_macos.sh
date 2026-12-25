#!/usr/bin/env bash
# Builds the universal macOS app: a .dmg for people and a .zip for the app's own update.
# Usage: packaging/build_macos.sh <version>    (on macOS with Go, the Xcode tools and the Wails CLI)
set -euo pipefail
. "$(dirname "$0")/common.sh" "${1:-}"

# Go 1.27 needs macOS 13. The C parts and Info.plist must say the same.
MACOS_MIN=13.0
fill "s/@MACOS_MIN@/$MACOS_MIN/" packaging/darwin/Info.plist
export MACOSX_DEPLOYMENT_TARGET=$MACOS_MIN
export CGO_CFLAGS="-O2 -mmacosx-version-min=$MACOS_MIN"
export CGO_LDFLAGS="-mmacosx-version-min=$MACOS_MIN"

wails_build -platform darwin/universal

APP="$STAGE/packaging/bin/EntryNav2 CarPlay Installer.app"
plutil -lint "$APP/Contents/Info.plist"

# "-" is an ad-hoc signature: Apple silicon needs one, but Gatekeeper still warns. Sign last, any
# later change inside the app breaks it. With a Developer ID: sign with that identity plus
# "--options runtime --timestamp", then notarise and staple the app before the zip and the DMG.
codesign --force --deep -s - "$APP"
codesign --verify --deep --strict --verbose=2 "$APP"

ZIP="$OUT/$NAME-$VERSION-macos-universal.zip"
DMG="$OUT/$NAME-$VERSION-macos-universal.dmg"
rm -f "$ZIP" "$DMG"
ditto -c -k --keepParent --norsrc --noextattr "$APP" "$ZIP"

mkdir "$STAGE/dmg"
ditto "$APP" "$STAGE/dmg/$(basename "$APP")"
ln -s /Applications "$STAGE/dmg/Applications"
hdiutil create -volname "EntryNav2 CarPlay Installer" -srcfolder "$STAGE/dmg" -fs HFS+ -format UDZO "$DMG"
hdiutil verify -quiet "$DMG"
ls -l "$ZIP" "$DMG"
