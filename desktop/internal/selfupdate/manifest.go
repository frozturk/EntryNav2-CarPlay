package selfupdate

import (
	"crypto/ed25519"
	_ "embed"
	"encoding/base64"
	"encoding/json"
	"strings"

	"golang.org/x/mod/semver"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release/gh"
)

// Names of the signed files in an app release.
const (
	ManifestName  = "installer-update.json"
	SignatureName = ManifestName + ".sig"
)

// MaxFileSize limits one update file.
const MaxFileSize = 512 << 20

// File is one update file in the manifest.
type File struct {
	Name   string `json:"name"`
	SHA256 string `json:"sha256"`
	Size   int64  `json:"size"`
}

// Manifest is installer-update.json.
type Manifest struct {
	Version string          `json:"version"` // without a "v"
	Files   map[string]File `json:"files"`   // key: platform
}

// Platforms are the keys of a complete manifest.
var Platforms = []string{"darwin-universal", "windows-amd64", "linux-amd64"}

// FileName is the only name an update file may have, or "" for an unknown platform.
func FileName(platform, version string) string {
	base := "EntryNav2-CarPlay-Installer-" + version + "-"
	switch platform {
	case "darwin-universal":
		return base + "macos-universal.zip"
	case "windows-amd64":
		return base + "windows-amd64.exe"
	case "linux-amd64":
		return base + "linux-amd64.AppImage"
	}
	return ""
}

//go:embed pubkey.txt
var pubkeyFile string

// PublicKey returns the key built into the app, or nil while there is only the placeholder.
func PublicKey() ed25519.PublicKey { return parseKey(pubkeyFile) }

func parseKey(text string) ed25519.PublicKey {
	for line := range strings.Lines(text) {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		b, err := base64.StdEncoding.DecodeString(line)
		if err != nil || len(b) != ed25519.PublicKeySize {
			return nil
		}
		return b
	}
	return nil
}

// verifyManifest checks everything that does not need the update file itself and returns the
// entry for this platform. tagVersion is the version in the release tag.
func verifyManifest(key ed25519.PublicKey, data, sig []byte, tagVersion, current, platform string) (File, error) {
	bad := func(why string) (File, error) { return File{}, api.E(api.ErrSignature, why) }
	if len(key) != ed25519.PublicKeySize {
		return bad("this build has no update key")
	}
	raw, err := base64.StdEncoding.DecodeString(strings.TrimSpace(string(sig)))
	if err != nil || !ed25519.Verify(key, data, raw) {
		return bad("wrong signature")
	}
	var m Manifest
	if err := json.Unmarshal(data, &m); err != nil {
		return bad("manifest: " + err.Error())
	}
	if !gh.ValidVersion("v"+m.Version) || m.Version != tagVersion {
		return bad("manifest is for another version")
	}
	if semver.Compare("v"+m.Version, "v"+current) <= 0 {
		return bad("version " + m.Version + " is not newer")
	}
	f, ok := m.Files[platform]
	if !ok {
		return bad("no file for " + platform)
	}
	if f.Name != FileName(platform, m.Version) || !gh.ValidSHA256(f.SHA256) || f.Size <= 0 || f.Size > MaxFileSize {
		return bad("bad entry for " + platform)
	}
	return f, nil
}
