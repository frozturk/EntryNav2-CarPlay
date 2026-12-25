# Shared by build_*.sh. Usage in those scripts: . common.sh "$1"
# Checks the version and copies desktop/ to a temp folder with the version filled in, so a build
# never changes the source tree. Sets VERSION, NAME, OUT and STAGE.

VERSION=${1:-}
if ! [[ $VERSION =~ ^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$ ]]; then
    echo "usage: $0 <version>, for example 1.2.3 or 1.2.3-beta.1" >&2
    exit 1
fi

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
NAME=EntryNav2-CarPlay-Installer
OUT=$HERE/bin
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$OUT"

tar -C "$HERE/.." --exclude ./packaging/bin -cf - . | tar -C "$STAGE" -xf -

# Windows and CFBundleVersion accept numbers only: 1.2.3-beta.1 becomes 1.2.3 there.
fill() { sed "$1" "$STAGE/$2" > "$STAGE/fill.tmp" && mv "$STAGE/fill.tmp" "$STAGE/$2"; }
fill "s/\"productVersion\": \"0.0.0\"/\"productVersion\": \"${VERSION%%-*}\"/" wails.json
fill "s/@VERSION@/$VERSION/" packaging/darwin/Info.plist
fill "s/@VERSION@/$VERSION/" packaging/windows/info.json

# The version must match go.mod. WAILS=<path> uses a CLI that is not in PATH.
WAILS=${WAILS:-wails}

# -s: no npm frontend. -m: no "go mod tidy". No bindings: the frontend uses window.go directly.
wails_build() {
    (cd "$STAGE" && "$WAILS" build -s -m -skipbindings -trimpath -nocolour \
        -ldflags "-X main.version=$VERSION" "$@")
}
