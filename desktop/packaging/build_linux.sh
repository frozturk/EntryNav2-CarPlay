#!/usr/bin/env bash
# Builds the Linux AppImage in Docker, on an old Ubuntu so that it also runs on older systems.
# Usage: packaging/build_linux.sh <version> [amd64|arm64]    (needs Docker)
# Releases are amd64 and are built on an amd64 computer (CI): Go crashes under Docker's emulation on
# an ARM computer. There, use arm64 for local tests.
set -euo pipefail
. "$(dirname "$0")/common.sh" "${1:-}"

ARCH=${2:-amd64}
case "$ARCH" in amd64|arm64) ;; *) echo "unknown architecture: $ARCH" >&2; exit 1 ;; esac
IMAGE=ubuntu:22.04@sha256:f8094bc50f643efc04935a4bc01e4050c7e117cfaefc6653c8215aa876f7762f

CONTAINER=$(docker create --platform "linux/$ARCH" "$IMAGE" \
    sh /src/packaging/linux/build_in_container.sh "$VERSION")
trap 'docker rm -f "$CONTAINER" >/dev/null; rm -rf "$STAGE"' EXIT
docker cp -q "$STAGE/." "$CONTAINER:/src"
docker start -a "$CONTAINER"

APPIMAGE="$OUT/$NAME-$VERSION-linux-$ARCH.AppImage"
docker cp -q "$CONTAINER:/out/app.AppImage" "$APPIMAGE"
chmod 755 "$APPIMAGE"
ls -l "$APPIMAGE"
