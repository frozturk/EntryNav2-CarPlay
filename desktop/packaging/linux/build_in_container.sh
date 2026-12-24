#!/bin/sh
# Builds /out/app.AppImage from desktop/ in /src. Called by ../build_linux.sh inside Ubuntu 22.04.
#
# Ubuntu 22.04 is the oldest Ubuntu with webkit2gtk 4.1; its glibc 2.35 sets the oldest system the
# app runs on. WebKitGTK is NOT inside the AppImage: it starts helper programs from a path fixed at
# build time and must fit the graphics driver of the computer. AppRun explains what to install when
# it is missing.
set -eu
version=$1

export DEBIAN_FRONTEND=noninteractive
apt-get -qq update
apt-get -qq install -y --no-install-recommends ca-certificates curl gcc libc6-dev libgtk-3-dev \
    libwebkit2gtk-4.1-dev pkg-config squashfs-tools >/dev/null

# Pinned downloads. The AppImage runtime is the static one, it does not need libfuse2.
go=1.27.3
runtime=20251108
arch=$(dpkg --print-architecture)
case "$arch" in
amd64) machine=x86_64
       go_sum=65efbc80fdc1fa2cd2631cad5b481777a68e8725f34e89f50fc6ac714e379b40
       runtime_sum=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d ;;
arm64) machine=aarch64
       go_sum=a06e99309dbcbdca1a8ccd2282c3ee146e55930886e26b4f1193269587165f49
       runtime_sum=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 ;;
esac
curl -fsSL --retry 3 -o /tmp/go.tgz "https://go.dev/dl/go$go.linux-$arch.tar.gz"
curl -fsSL --retry 3 -o /tmp/runtime \
    "https://github.com/AppImage/type2-runtime/releases/download/$runtime/runtime-$machine"
printf '%s  %s\n' "$go_sum" /tmp/go.tgz "$runtime_sum" /tmp/runtime | sha256sum -c -
tar -C /usr/local -xzf /tmp/go.tgz

# The same tags "wails build" uses, so the Wails CLI is not needed here.
cd /src
CGO_ENABLED=1 GOTOOLCHAIN=local /usr/local/go/bin/go build -trimpath -buildvcs=false \
    -tags desktop,production,webkit2_41 -ldflags "-s -w -X main.version=$version" \
    -o /AppDir/usr/bin/entrynav2-carplay-installer .

install -m 755 packaging/linux/AppRun /AppDir/AppRun
install -m 644 packaging/linux/entrynav2-carplay-installer.desktop /AppDir/
install -m 644 packaging/appicon.png /AppDir/entrynav2-carplay-installer.png
ln -s entrynav2-carplay-installer.png /AppDir/.DirIcon

# An AppImage is the runtime followed by a squashfs of the AppDir.
mksquashfs /AppDir /tmp/fs -root-owned -noappend -no-progress -quiet -comp zstd
mkdir -p /out
cat /tmp/runtime /tmp/fs > /out/app.AppImage
